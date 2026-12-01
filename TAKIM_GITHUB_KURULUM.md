# CrabGame – GitHub araçları kurulumu (takım için)

Projede iki editör eklentisi var:

- **GitAutoSync**: Unreal açılırken GitHub'da yeni değişiklik var mı bakar, "pull?" diye sorar. Kapanırken "commit + push?" diye sorar.
- **TeamPresence**: Projeyi kimin açtığını ve aynı level/asset'i başka biri açmışsa uyarıyı gösterir.

İkisinin de çalışması için bilgisayarında **git** olması ve projenin **GitHub'dan clone'lanmış** olması (ZIP indirilmemiş olması) gerekir.

---

## Adım adım

1. **GitHub hesabın projeye ekli mi?** Yusuf'a GitHub kullanıcı adını yolla. Davet maili gelince **Accept invitation** de. Repo: `https://github.com/ysfey/crabLife`
2. **Unreal Engine 5.8** kurulu olsun (Epic Games Launcher).
3. **Yapay zeka aracını aç** (Claude Code / Claude masaüstü uygulamasının Code sekmesi, Cursor vb. — bilgisayarında komut çalıştırabilen bir araç olmalı). Çalışma klasörü olarak projenin olduğu klasörü seç. Projen henüz yoksa `Belgeler` klasörünü seç.
4. Aşağıdaki **PROMPT** bölümünün tamamını kopyala, yapay zekaya yapıştır, gönder.
5. Yapay zeka izin isterse (winget ile kurulum, komut çalıştırma) **izin ver**.
6. Git kurulduktan sonra ilk GitHub bağlantısında **tarayıcı açılır**: GitHub hesabınla giriş yap, **Authorize** de. Şifreni yapay zekaya yazma, sadece açılan pencereye yaz.
7. Yapay zeka "hazır" deyince **Unreal'ı projeyle aç** (`CrabGame_Last.uproject`).
   - Açılışta "GitHub'da yeni değişiklik var, pull?" sorusu gelebilir → **Evet**.
   - Sağ altta TeamPresence bildirimi / ekip listesi görünmeli.
8. Çalışırken: Unreal'ı kapatırken "commit + push?" sorusuna **Evet** de, kısa bir başlık yaz (ör. `level 2 kapı eklendi`). Böylece değişikliğin herkese gider.
9. Bir şey çalışmazsa: Unreal'ı kapat, yapay zekaya "**Unreal'ı açtım, GitAutoSync ya da TeamPresence çalışmadı, logu kontrol et**" yaz. Prompt'taki son adımı yapar.

**Kurallar:** Aynı level'ı iki kişi aynı anda düzenlemeyin (TeamPresence bu yüzden var). Unreal açıkken GitHub Desktop'tan pull yapmayın.

---

## PROMPT (bunu kopyala-yapıştır)

```text
Benim için CrabGame Unreal projesinin GitHub araçlarını (GitAutoSync ve TeamPresence eklentileri) bu Windows bilgisayarda çalışır hale getir. Komutları sen çalıştır, her adımın sonucunu bana kısaca Türkçe söyle. Bilgisayarımda büyük ihtimalle terminal için git kurulu değil.

Proje bilgileri:
- GitHub repo: https://github.com/ysfey/crabLife.git  (ana dal: main)
- Unreal Engine sürümü: 5.8
- Proje dosyası: CrabGame_Last.uproject
- Eklentiler repo içinde hazır derlenmiş geliyor: Plugins/GitAutoSync ve Plugins/TeamPresence (Binaries/Win64 içinde .dll var). Derleme gerekmez.
- GitAutoSync git.exe'yi şu sırayla arar: PATH, C:\Program Files\Git\cmd, %LOCALAPPDATA%\Programs\Git\cmd, sonra GitHub Desktop'un kendi git'i.

Sırayla yap:

1. git kontrolü: `git --version` çalıştır. Yoksa Git for Windows kur: `winget install --id Git.Git -e --source winget --accept-package-agreements --accept-source-agreements`. winget yoksa bana https://git-scm.com/download/win adresinden kurmamı söyle ve bekle. Kurulumdan sonra PATH yenilenmemiş olabilir; "C:\Program Files\Git\cmd\git.exe" tam yoluyla tekrar dene. Sadece GitHub Desktop'un git'ine güvenme, Git for Windows kur (içinde Git Credential Manager var, push için lazım).

2. Kimlik: `git config --global user.name` ve `user.email` boşsa bana adımı ve GitHub e-postamı sor, sonra ayarla. Kendin uydurma.

3. Proje klasörü: CrabGame_Last.uproject dosyasını bul (çalışma klasöründe ve Belgeler altında ara).
   - Bulursan ve içinde .git klasörü varsa: `git remote -v` ile origin'in https://github.com/ysfey/crabLife.git olduğunu kontrol et. Farklıysa bana göster ve düzeltmeden önce sor.
   - Bulursan ama .git klasörü YOKSA (ZIP ile indirilmiş): bunu bana söyle. O klasöre dokunma, silme. Yanına yeni bir klasöre clone al.
   - Hiç yoksa: Belgeler altına clone al: `git clone https://github.com/ysfey/crabLife.git CrabGame_Last`
   - Clone ya da ilk erişimde tarayıcıda GitHub girişi açılabilir; bana "tarayıcıda GitHub'a giriş yap ve Authorize de" de ve bekle. Şifremi ya da token'ımı senden yazmanı istemiyorum, sen de isteme.

4. Erişim testi: proje klasöründe `git fetch origin` ve `git status` çalıştır.
   - "Repository not found" veya 403 alırsan: büyük ihtimalle repo davetini kabul etmedim. Bana https://github.com/ysfey/crabLife adresine gidip daveti kabul etmemi söyle.
   - Yerel değişiklik varsa ve dal geride kalmışsa: hiçbir şeyi silme, reset/force kullanma. Değişen dosyaları bana listele ve ne yapacağımı sor.
   - Temizse ve geride kalmışsa: `git pull --ff-only origin main`.

5. Eklenti kontrolü: şu dosyalar var mı bak:
   - Plugins/GitAutoSync/Binaries/Win64/UnrealEditor-GitAutoSync.dll
   - Plugins/TeamPresence/Binaries/Win64/UnrealEditor-TeamPresence.dll
   - Config/DefaultEditor.ini içinde [/Script/TeamPresence.TeamPresenceProjectSettings] bölümü ve DatabaseUrl satırı
   Eksik varsa bana söyle (pull eksik olabilir). Config dosyalarını kendin düzenleme, içindeki anahtarı bana ya da başka yere yazma.

6. Unreal 5.8 kurulu mu kontrol et (ör. "C:\Program Files\Epic Games\UE_5.8"). Yoksa Epic Games Launcher'dan kurmamı söyle.

7. Bitince bana özetle: git nerede, proje hangi klasörde, hangi dalda, son commit ne. Sonra "Unreal'ı CrabGame_Last.uproject ile aç, açılışta pull sorusuna Evet de, kapatırken commit+push sorusuna Evet de" diye söyle.

8. Ben Unreal'ı açıp kapattıktan sonra sorun dersem: proje klasöründe Saved/Logs/CrabGame_Last.log dosyasında "LogGitAutoSync" ve "LogTeamPresence" satırlarını ara.
   - "Using git:" satırı hangi git'i kullandığını gösterir.
   - "git.exe bulunamadi" yazıyorsa 1. adımı tekrar kontrol et.
   - LogTeamPresence satırı hiç yoksa eklenti yüklenmemiştir: Unreal'da Edit > Plugins'te TeamPresence'ın açık olduğunu kontrol etmemi söyle.
   - push hatası (authentication / 403) varsa 3. ve 4. adımdaki giriş/davet durumunu kontrol et.
   Bulduğun hata satırlarını bana göster, tahmin yürütme.

Yasaklar: git push --force, git reset --hard, git clean, klasör silme yapma. Benim yerime commit/push atma; onu Unreal kapanırken ben yaparım. Emin olmadığın her adımda önce bana sor.
```
