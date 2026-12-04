SmartSpot : Application web de gestion de places de parking en temps réel (Flask + SQLite).

Prérequis : Python 3.10+, pip

Installation :

git clone (le url)

cd smartspot

pip install -r requirements.txt


Base de données : smartspot.db est déjà inclus dans le repo, rien à faire. Pour la recréer vierge :

python database.py


Comptes de test : admin/admin123, prof/prof123, etudiant/etudiant123

Lancer l'appli :

python app.py

Puis ouvrir http://localhost:5001


Mode simulation (sans Arduino), dans un second terminal :

python serial_reader.py --sim


Avec un vrai Arduino :

python serial_reader.py


Lanceur tout-en-un (Site + BDD + Cloudflared + Arduino en une seule commande) :

python launcher.py

Options utiles :
  python launcher.py --port /dev/cu.usbmodem1101   (forcer le port série)
  python launcher.py --sim                          (mode simulation sans Arduino)


Générer / récupérer l'exécutable Windows portable (SmartSpot.exe) :
- Depuis Windows : double-cliquer sur build_exe.bat (génère dist\SmartSpot.exe avec cloudflared intégré).
- Depuis macOS / Linux : pousser sur GitHub (branche main) puis télécharger l'artifact "SmartSpot-Windows-Portable" dans l'onglet Actions.
- Au lancement, SmartSpot.exe crée/réutilise smartspot.db dans le même dossier, démarre le site, la liaison Arduino et le tunnel Cloudflared, puis affiche clairement l'URL publique dans la console.
