# Team Presence

Unreal Editor plugin. Shows who has the project open right now, which level and assets they have open or
modified, and warns before two people edit the same asset. Data goes through a Firebase Realtime Database.
Editor-only, Win64.

## Install in another project

1. Copy the `TeamPresence` folder into `<Project>/Plugins/`.
   The zip from `Tools/Package-TeamPresence.ps1` already contains binaries for one engine version.
   For another engine version, or from source, the project needs a C++ toolchain: right-click the
   `.uproject` > Generate Visual Studio project files, then build the editor.
2. Open the project. Enable the plugin if it is not on (Edit > Plugins > Team Presence).
3. Create a Firebase project with a Realtime Database. Enable Authentication > Sign-in method > Anonymous.
4. Project Settings > Plugins > Team Presence:
   - `Realtime Database URL`: address shown at the top of the Realtime Database page.
   - `Web API Key`: Project settings > General. Empty means the database rules must be public.
   - `Project Id`: optional. Empty uses the `.uproject` name. Teammates must end up with the same value.
5. Commit `Config/DefaultEditor.ini` so the whole team shares the settings.
   Each person sets their own display name in Editor Preferences > Plugins > Team Presence.

## One database, many projects

Each project writes under `/presence/<Project Id>/`. Several projects can share one Firebase database.
Rules example (any signed-in user):

```json
{ "rules": { "presence": { ".read": "auth != null", "$project": { ".write": "auth != null" } } } }
```

## Notes

- Data per person: display name, machine name, level, open and modified asset paths, timestamps. No file contents.
- The Ayetel Kursi toolbar button plays `Resources/AyetelKursi.wav` (6.4 MB). Delete the wav to shrink the package.
- Entries older than `Offline after` are hidden; entries older than a day are deleted.

- Moving from the old version: its entries sit directly under `/presence/`. They are ignored now; delete them in the Firebase console.

## Build a package

```powershell
.\Tools\Package-TeamPresence.ps1   # writes Dist\TeamPresence-UE<ver>.zip
```
