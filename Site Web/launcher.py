"""
launcher.py — Lanceur tout-en-un SmartSpot (Serveur Flask + BDD + Cloudflared + Arduino)
Peut être exécuté directement via Python ou compilé en exécutable portable (.exe).
"""
import argparse
import atexit
import logging
import os
import re
import shutil
import subprocess
import sys
import threading
import time

import requests
import serial

if getattr(sys, 'frozen', False):
    BUNDLE_DIR = sys._MEIPASS
    DATA_DIR = os.path.dirname(sys.executable)
else:
    BUNDLE_DIR = os.path.dirname(os.path.abspath(__file__))
    DATA_DIR = BUNDLE_DIR

TRYCLOUDFLARE_RE = re.compile(r'https://[a-zA-Z0-9-]+\.trycloudflare\.com')

_cloudflared_proc = None
_stop_event = threading.Event()


def trouver_cloudflared():
    """Cherche l'exécutable cloudflared à côté du lanceur, dans le bundle PyInstaller, puis dans le PATH."""
    noms = ['cloudflared.exe', 'cloudflared']
    for dossier in (DATA_DIR, BUNDLE_DIR):
        for nom in noms:
            chemin = os.path.join(dossier, nom)
            if os.path.isfile(chemin):
                return chemin
    return shutil.which('cloudflared')


def arreter_cloudflared():
    """Termine proprement le processus cloudflared s'il est en cours d'exécution."""
    global _cloudflared_proc
    proc = _cloudflared_proc
    _cloudflared_proc = None
    if proc is None or proc.poll() is not None:
        return
    try:
        proc.terminate()
        proc.wait(timeout=3)
    except Exception:
        try:
            proc.kill()
        except Exception:
            pass


def initialiser_bdd():
    """Initialise smartspot.db à côté de l'exécutable s'il n'existe pas encore."""
    import database

    if not os.path.exists(database.DB_PATH):
        print(f"[BDD] Création de la base de données : {database.DB_PATH}")
        database.init_db()
    else:
        print(f"[BDD] Base prête : {database.DB_PATH}")


def demarrer_flask(http_port):
    """Lance le serveur Flask dans un thread daemon sans logs HTTP parasites."""
    import app as flask_app_module

    logging.getLogger('werkzeug').setLevel(logging.ERROR)
    flask_app_module.app.logger.disabled = True

    def _run():
        flask_app_module.app.run(
            host='0.0.0.0',
            port=http_port,
            debug=False,
            use_reloader=False,
            threaded=True,
        )

    thread = threading.Thread(target=_run, name='FlaskServer', daemon=True)
    thread.start()
    return thread


def attendre_flask(http_port, timeout=10.0):
    """Attend que le serveur Flask local réponde avant de démarrer le tunnel et l'Arduino."""
    url = f'http://127.0.0.1:{http_port}/api/places'
    limite = time.time() + timeout
    while time.time() < limite and not _stop_event.is_set():
        try:
            r = requests.get(url, timeout=1)
            if r.status_code == 200:
                print(f"[SITE] Serveur Flask démarré sur http://localhost:{http_port}")
                return True
        except requests.RequestException:
            pass
        time.sleep(0.25)
    print(f"[ATTENTION] Le serveur Flask met du temps à répondre sur le port {http_port}.")
    return False


def afficher_banniere_url(public_url, http_port):
    """Affiche clairement l'URL publique Cloudflared et l'URL locale dans la console."""
    print("\n" + "=" * 64)
    print("  SMARTSPOT EST EN LIGNE !")
    print(f"  URL PUBLIQUE : {public_url}")
    print(f"  URL LOCALE   : http://localhost:{http_port}")
    print("=" * 64 + "\n", flush=True)


def demarrer_cloudflared(http_port):
    """Démarre cloudflared en arrière-plan et extrait l'URL publique générée."""
    global _cloudflared_proc

    exe = trouver_cloudflared()
    if not exe:
        print("\n[ATTENTION] Exécutable 'cloudflared' introuvable.")
        print("  Le site reste accessible en local uniquement : http://localhost:" + str(http_port))
        print("  Placez cloudflared.exe à côté de l'application ou installez cloudflared dans le PATH.\n")
        return None

    print(f"[TUNNEL] Démarrage de cloudflared ({exe})...")
    cmd = [exe, 'tunnel', '--url', f'http://127.0.0.1:{http_port}']
    creationflags = subprocess.CREATE_NO_WINDOW if sys.platform == 'win32' and hasattr(subprocess, 'CREATE_NO_WINDOW') else 0

    _cloudflared_proc = subprocess.Popen(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding='utf-8',
        errors='replace',
        bufsize=1,
        creationflags=creationflags,
    )

    def _lire_sortie():
        url_affichee = False
        try:
            for ligne in _cloudflared_proc.stdout:
                if _stop_event.is_set():
                    break
                match = TRYCLOUDFLARE_RE.search(ligne)
                if match and not url_affichee:
                    url_affichee = True
                    afficher_banniere_url(match.group(0), http_port)
        except Exception:
            pass
        if not url_affichee and not _stop_event.is_set():
            print("[ATTENTION] cloudflared s'est arrêté avant de fournir une URL publique.")

    thread = threading.Thread(target=_lire_sortie, name='CloudflaredReader', daemon=True)
    thread.start()
    return thread


def boucle_arduino(forced_port, use_sim):
    """Maintient la liaison série Arduino <-> Flask/BDD avec reconnexion automatique."""
    import serial_reader

    if use_sim:
        serial_reader.mode_simulation()
        return

    message_attente_affiche = False
    while not _stop_event.is_set():
        port = forced_port or serial_reader.detecter_port()
        if not port:
            if not message_attente_affiche:
                print("[ARDUINO] Aucun Arduino détecté. Branchez la carte en USB (nouvel essai toutes les 3s)...")
                message_attente_affiche = True
            _stop_event.wait(3)
            continue

        message_attente_affiche = False
        ser = None
        try:
            print(f"[ARDUINO] Connexion sur {port} à {serial_reader.BAUD_RATE} bauds...")
            ser = serial.Serial(port, serial_reader.BAUD_RATE, timeout=0.5)
            time.sleep(2)
            print("[ARDUINO] Connecté ! Synchronisation en cours...")

            dernier_etat_reserve = {1: False, 2: False, 3: False}
            serial_reader.synchroniser_reservations(ser, dernier_etat_reserve, force=True)
            derniere_synchro = time.time()

            while not _stop_event.is_set():
                while ser.in_waiting > 0:
                    ligne = ser.readline().decode('utf-8', errors='ignore').strip()
                    if ligne:
                        serial_reader.traiter_ligne(ligne)

                if time.time() - derniere_synchro >= serial_reader.SYNC_INTERVAL:
                    serial_reader.synchroniser_reservations(ser, dernier_etat_reserve)
                    derniere_synchro = time.time()

                time.sleep(0.1)

        except serial.SerialException as e:
            print(f"[ARDUINO] Liaison interrompue ({e}). Reconnexion dans 3s...")
        except Exception as e:
            print(f"[ARDUINO] Erreur inattendue ({e}). Reconnexion dans 3s...")
        finally:
            if ser and ser.is_open:
                try:
                    ser.close()
                except Exception:
                    pass
        _stop_event.wait(3)


def main():
    parser = argparse.ArgumentParser(description='SmartSpot — Lanceur portable tout-en-un')
    parser.add_argument('--port', help='Port série Arduino (ex: COM3, /dev/cu.usbmodem1101)')
    parser.add_argument('--sim', action='store_true', help='Mode simulation sans Arduino')
    parser.add_argument('--http-port', type=int, default=5001, help='Port HTTP local Flask (défaut: 5001)')
    args = parser.parse_args()

    os.environ['SMARTSPOT_URL'] = f'http://127.0.0.1:{args.http_port}'

    atexit.register(arreter_cloudflared)

    print("================================================================")
    print("  SmartSpot — Démarrage du système complet")
    print("================================================================")

    initialiser_bdd()
    demarrer_flask(args.http_port)
    attendre_flask(args.http_port)
    demarrer_cloudflared(args.http_port)

    arduino_thread = threading.Thread(
        target=boucle_arduino,
        args=(args.port, args.sim),
        name='ArduinoBridge',
        daemon=True,
    )
    arduino_thread.start()

    print("[INFO] Appuyez sur Ctrl+C (ou fermez cette fenêtre) pour tout arrêter.\n")
    try:
        while not _stop_event.is_set():
            time.sleep(0.5)
    except KeyboardInterrupt:
        print("\n[STOP] Arrêt de SmartSpot en cours...")
    finally:
        _stop_event.set()
        arreter_cloudflared()


if __name__ == '__main__':
    main()
