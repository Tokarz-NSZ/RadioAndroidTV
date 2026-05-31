# Radio Tokarz TV

Radio Tokarz TV to natywna aplikacja radia internetowego dla Android TV / Google TV. Projekt powstal jako port i uproszczenie windowsowej aplikacji wzorcowej z pliku `main.cpp`.

## Status projektu

Gotowe:

- pobieranie listy polskich stacji z `radio-browser.info`,
- fallback lista stacji, gdy API nie odpowiada,
- odtwarzanie streamow internetowych przez AndroidX Media3 / ExoPlayer,
- obsluga playlist `.pls`, `.m3u`, `.m3u8` przed startem odtwarzania,
- odczyt metadanych ICY z ExoPlayera,
- parser metadanych `autor / tytul` z separatorami ` - `, ` / `, en dash i em dash,
- wyswietlanie nazwy stacji, wykonawcy, tytulu, statusu streamu i informacji debug,
- lokalne logo stacji z `app/src/main/assets/logos`,
- dopasowanie logo wedlug uporzadkowanej listy fragmentow z `main.cpp`,
- fallback do inicjalow stacji, gdy logo nie zostanie dopasowane,
- pobieranie okladek utworow asynchronicznie,
- kolejnosc zrodel okladek jak w aplikacji Windows: iTunes, Deezer, Last.fm, MusicBrainz + Cover Art Archive,
- obsluga pilota Android TV: START/STOP, poprzednia/nastepna stacja, CH+ i CH-,
- aktualny ekran UI z lewym panelem sterowania, srodkowym panelem metadanych, prawa okladka/logo i dolnym placeholderem pod analizator widma.
- zapisanie pobranej listy stacji z `radio-browser.info` jako zapas gdy nie ma połączenia z API,
- rozwijana lista stacji,
- trwala baza ulubionych/stacji z przyciskami w ui,

Nie jest jeszcze gotowe:

- tryb release/signing,
- testy automatyczne,
- prawdziwy audio spectrum analyzer,

## Technologie

- Jezyk: Kotlin
- Platforma: Android TV / Google TV
- UI: Jetpack Compose + Material 3
- Audio: AndroidX Media3 / ExoPlayer
- HTTP: OkHttp
- JSON: Kotlinx Serialization
- Obrazy: Coil Compose
- Build: Gradle Wrapper + Android Gradle Plugin
- Minimalny Android: API 26
- Target/compile SDK: API 35
- JVM target: 17

## Najwazniejsze katalogi i pliki

Pliki konfiguracyjne projektu:

- `settings.gradle.kts` - definicja projektu Gradle i modulu `:app`.
- `build.gradle.kts` - wersje pluginow Gradle/Kotlin/Android.
- `gradle.properties` - ustawienia AndroidX i Gradle.
- `gradlew`, `gradlew.bat` - Gradle Wrapper.
- `gradle/wrapper/gradle-wrapper.properties` - wersja dystrybucji Gradle.
- `app/build.gradle.kts` - konfiguracja modulu Android, zaleznosci i SDK.
- `app/src/main/AndroidManifest.xml` - manifest aplikacji Android TV.

Kod aplikacji:

- `app/src/main/java/pl/tokarz/radio/MainActivity.kt`
  UI w Compose, layout ekranu, obsluga pilota CH+/CH-, fokus START/STOP, przyciski i panel widma.

- `app/src/main/java/pl/tokarz/radio/RadioViewModel.kt`
  Stan ekranu, zmiana stacji, start/stop, aktualizacja logo, coverow i metadanych.

- `app/src/main/java/pl/tokarz/radio/RadioPlayer.kt`
  ExoPlayer, audio attributes, start/stop streamu, odczyt ICY metadata.

- `app/src/main/java/pl/tokarz/radio/RadioRepository.kt`
  Pobieranie stacji z radio-browser, fallback stacji, rozwiazywanie playlist, pobieranie okladek z iTunes/Deezer/Last.fm/MusicBrainz/CAA.

- `app/src/main/java/pl/tokarz/radio/LogoMatcher.kt`
  Dopasowanie lokalnych logo do nazw stacji wedlug logiki przeniesionej z `main.cpp`.

- `app/src/main/java/pl/tokarz/radio/Models.kt`
  Modele danych oraz parser metadanych ICY.

Zasoby:

- `app/src/main/assets/logos/`
  Lokalny zestaw PNG z logo stacji. Ten katalog jest potrzebny do budowania aplikacji z lokalnymi logotypami.

- `logos_src/`
  Oryginalny katalog z logo dodany przez autora projektu. Aktualnie logo zostaly skopiowane do `app/src/main/assets/logos/`, ktory jest katalogiem uzywanym przez Androida.

- `main.cpp`
  Windowsowa aplikacja wzorcowa. Nie jest kompilowana w Androidzie, ale jest waznym punktem odniesienia dla metadanych, logo i coverow.

## Pliki/katalogi potrzebne do zbudowania

Potrzebne:

- `settings.gradle.kts`
- `build.gradle.kts`
- `gradle.properties`
- `gradlew.bat`
- `gradlew`
- `gradle/wrapper/`
- `app/build.gradle.kts`
- `app/src/main/`
- `app/src/main/java/pl/tokarz/radio/`
- `app/src/main/assets/logos/`
- `app/src/main/res/`

Nie sa potrzebne do zbudowania:

- `.gradle/`
- `.idea/`
- `app/build/`
- `build/`
- `.tmp_wrapper_extract/`

Te katalogi sa generowane lokalnie przez Android Studio/Gradle i powinny pozostac poza repozytorium.

## Wymagania lokalne

Zainstaluj:

- Android Studio,
- Android SDK z platform-tools,
- JDK 17.

Sprawdzenie Javy:

```powershell
java -version
```

Sprawdzenie ADB:

```powershell
C:\Users\mariu\AppData\Local\Android\Sdk\platform-tools\adb.exe devices
```

## Budowanie z PowerShell

W katalogu projektu:

```powershell
cd C:\Users\mariu\radio\RadioAndroidTV
.\gradlew.bat assembleDebug
```

Wynikowy APK:

```text
app/build/outputs/apk/debug/app-debug.apk
```

## Uruchamianie z Android Studio

Najprostsza sciezka:

1. Otworz katalog `C:\Users\mariu\radio\RadioAndroidTV` w Android Studio.
2. Poczekaj na Gradle Sync.
3. Wybierz konfiguracje `app`.
4. Wybierz emulator Android TV albo prawdziwy TV.
5. Kliknij `Run 'app'` albo `Debug 'app'`.

Android Studio samo zbuduje i zainstaluje aktualna wersje aplikacji. Nie trzeba wtedy osobno uruchamiac `assembleDebug`.

## Instalacja na prawdziwym TV przez ADB

Przykladowy TV w sieci:

```text
192.168.1.12:5555
```

Polaczenie:

```powershell
C:\Users\mariu\AppData\Local\Android\Sdk\platform-tools\adb.exe connect 192.168.1.12:5555
```

Instalacja debug APK:

```powershell
C:\Users\mariu\AppData\Local\Android\Sdk\platform-tools\adb.exe -s 192.168.1.12:5555 install -r app\build\outputs\apk\debug\app-debug.apk
```

Uruchomienie aplikacji:

```powershell
C:\Users\mariu\AppData\Local\Android\Sdk\platform-tools\adb.exe -s 192.168.1.12:5555 shell am start -n pl.tokarz.radio/.MainActivity
```

Sprawdzenie, czy aplikacja jest zainstalowana:

```powershell
C:\Users\mariu\AppData\Local\Android\Sdk\platform-tools\adb.exe -s 192.168.1.12:5555 shell pm list packages | findstr radio
```

Jesli jest podlaczony emulator i TV jednoczesnie, zawsze uzywaj `-s 192.168.1.12:5555`, bo inaczej ADB zglosi `more than one device/emulator`.

## Debugowanie

Logcat dla aplikacji/audio:

```powershell
C:\Users\mariu\AppData\Local\Android\Sdk\platform-tools\adb.exe -s 192.168.1.12:5555 logcat | findstr /i "ExoPlayer MediaCodec AudioTrack RadioTokarz"
```



## Aktualny opis UI

- Lewy panel: `Poprzednia stacja`, `Nastepna stacja`, `Start Stop`, `Pole szukania`.
- Srodek: pojedyncza `Lista stacji`, `Nazwa wykonawcy`, `Tytul utworu`, `Status streamu`.
- Prawa strona: `Okladka logo` albo `Inicjaly stacji`.
- Dol: `Panel widma`, obecnie placeholder z napisem `wersja 3`.

## Uwagi dla kolejnej osoby/AI

- Nie usuwac `main.cpp`; to wazne zrodlo logiki wzorcowej.
- Przy zmianach coverow porownuj z `FetchCoverAsync` w `main.cpp`.
- UI jest w Compose, bez XML layoutow.
- Projekt jest aplikacja Android, a nie projektem C++ mimo obecnosci `main.cpp`.
- Lokalny zestaw logo musi byc w `app/src/main/assets/logos/`, bo aplikacja laduje je przez `android_asset`.
