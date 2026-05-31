// ============================================================================
//  Radio Tokarz 2026 — Internet Radio Player for Windows 10/11 64 bit
//  Single-file Win32 application (main.cpp + resources.rc)
// ============================================================================
//
//  ARCHITEKTURA:
//  - Win32 API + Direct2D (rendering UI, bitmaps)
//  - DirectWrite (czcionki, tekst)
//  - FFmpeg (dekodowanie strumieni audio: MP3, AAC, OGG)
//  - WinHTTP (pobieranie okładek albumów, metadanych ICY)
//  - Windows Imaging Component / WIC (dekodowanie PNG/JPG)
//  - WASAPI/WinMM (odtwarzanie audio)
//
//  BUDOWANIE:
//  - Kompilator: MSVC (x64 Native Tools Command Prompt for VS)
//  - Komenda: build.bat
//  - Zależności: deps\ffmpeg\{include,lib}
//  - Zasoby: resources.rc → resources.res (rc.exe)
//  - Wyjście: RadioTokarz.exe
//
//  STRUKTURA KODU (kolejność w pliku):
//  1. Includes, defines, struktury danych (AppState, Station, PlayerStatus)
//  2. Globalne zmienne (g_state)
//  3. Wątki: StationLoaderThread, PlaybackThread, OnlineCheckerThread (cykliczny co 30s)
//  4. Klasa AppWindow — rendering (Direct2D), obsługa wiadomości Win32
//     - FetchLogoAsync  — ładowanie logo stacji z zasobów EXE (BUNDLED_LOGOS)
//     - FetchCoverAsync — pobieranie okładki albumu z MusicBrainz/Cover Art Archive
//     - Render()        — rysowanie UI (zegar, stacja, metadata, logo/okładka)
//  5. WndProc — obsługa komunikatów Windows
//  6. WinMain — punkt wejścia
//
//  LOGO STACJI:
//  - Pliki PNG w katalogu logos_src\ bundlowane w EXE jako zasoby RCDATA (rc.exe)
//  - Mapowanie nazwa stacji → zasób w tablicy BUNDLED_LOGOS[] (FetchLogoAsync)
//  - Dopasowanie: normalizacja nazwy (małe litery, bez ogonków, tylko alfanum)
//    + 12-krokowy algorytm fuzzy matching (patrz funkcja NameMatches)
//  - Lista posortowana od najdłuższej do najkrótszej nazwy (mniej fałszywych trafień)
//  - Brak dopasowania → wyświetlane inicjały stacji
//
//  OKŁADKI ALBUMÓW:
//  - Pobierane asynchronicznie z MusicBrainz + Cover Art Archive
//  - Wyświetlane min. 3 sekundy po załadowaniu logo stacji (LOGO_MIN_MS)
//  - Cache w pamięci (coverBitmap, logoBitmap) — czyszczone przy zmianie stacji
//
//  LISTA STACJI:
//  - Pobierana z radio-browser.info API przy starcie
//  - Fallback: 10 wbudowanych stacji (FALLBACK_STATIONS) gdy brak internetu
//  - Filtrowanie przez pole tekstowe w dropdown
//
//  ZASOBY (resources.rc):
//  - 101  ICON    radio.ico
//  - 201  BINARY  DSEG7Classic-Regular.ttf  (czcionka zegara)
//  - 301+ RCDATA  logos_src\*.png           (logo stacji, ID kolejne od 301)
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE
#define _UNICODE

// ── Windows / COM ───────────────────────────────────────────
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <shellapi.h>

// ── Direct2D / DirectWrite / WIC ────────────────────────────
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")

// ── WASAPI ──────────────────────────────────────────────────
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>

// ── STL ─────────────────────────────────────────────────────
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <map>
#include <algorithm>
#include <cmath>
#include <cassert>
#include <memory>
#include <span>
#include <optional>
#include <functional>
#include <cctype>
#include <cstring>

// ── WinHTTP (for radio-browser.info + stream) ───────────────
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

// ── FFmpeg (static) ─────────────────────────────────────────
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#pragma comment(lib, "avcodec.lib")
#pragma comment(lib, "avformat.lib")
#pragma comment(lib, "avutil.lib")
#pragma comment(lib, "swresample.lib")

// ── Link libs ───────────────────────────────────────────────
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "winmm.lib")

// ── Resource IDs ────────────────────────────────────────────
#define IDI_RADIO   101
#define IDC_COMBO   201
#define IDC_BTN     202
#define IDC_SLIDER  203
#define WM_STATIONS_LOADED  (WM_USER + 1)
#define WM_STATUS_UPDATE    (WM_USER + 2)
#define WM_META_UPDATE      (WM_USER + 3)
#define WM_COVER_READY      (WM_USER + 4)  // lParam = ptr do std::vector<BYTE> z danymi obrazka
#define WM_LOGO_READY       (WM_USER + 5)  // lParam = ptr do std::vector<BYTE> z logo stacji
// ── ID zasobu czcionki DSEG7 (musi zgadzać się z resources.rc) ──────────────
#define IDR_FONT_DSEG7  201
// -- Logo stacji bundlowane jako zasoby RCDATA ----------------
#include "logo_ids.h"

// ============================================================
//  Constants & Config
// ============================================================
static constexpr int   WIN_W         = 480;
static constexpr int   WIN_H         = 270;
static constexpr int   RENDER_FPS    = 60;
static constexpr int   BUFFER_SEC    = 3;
static constexpr int   MAX_STATIONS  = 500;     // maksymalna ilość stacji pobieranych z internetu
static constexpr float VU_ATTACK           = 0.70f;   // szybkie wejście poziomu
static constexpr float VU_DECAY            = 0.28f;   // wolniejsze opadanie, jak segmentowy meter
static constexpr float VU_SHAPE_EXP        = 0.95f;   // wykładnik potęgi — kompresja logarytmiczna (< 1.0 = podbicie słabych sygnałów)
static constexpr float VU_SHAPE_GAIN       = 1.00f;   // mnożnik po potędze — ogólne podbicie zakresu
static constexpr UINT64 VU_DISPLAY_DELAY_MS = 2000;   // opóźnienie VU względem WASAPI (ms) — skoryguj na ucho do 2200–2500
static constexpr UINT64 VU_DIM_AFTER_MS    = 1000;   // po ilu ms ciszy nieaktywne segmenty gasną (płynnie)
static constexpr float COVER_SIZE          = 118.f;   // kwadrat okładki albumu (px)

// ── Kolory czcionek i UI — zmień tutaj, działa wszędzie ─────────────────────
// Tło aplikacji
static constexpr D2D1_COLOR_F CLR_BACKGROUND_DARK      = {0.11f, 0.11f, 0.13f, 1.f};
static constexpr D2D1_COLOR_F CLR_BACKGROUND_LIGHT     = {0.94f, 0.94f, 0.96f, 1.f};

// Kolor akcentu (niebieski) — czcionki, VU meter, suwak, zaznaczenie listy
static constexpr D2D1_COLOR_F CLR_ACCENT_FONT_DARK     = {0.10f, 0.35f, 1.00f, 1.f}; // jasny niebieski (ciemny tryb)
static constexpr D2D1_COLOR_F CLR_ACCENT_FONT_LIGHT    = {0.05f, 0.45f, 0.90f, 1.f}; // głębszy niebieski (jasny tryb)

// Tekst na tle akcentowym (niebieski pasek zaznaczenia, otwarty dropdown)
static constexpr D2D1_COLOR_F CLR_TEXT_ON_ACCENT       = {1.00f, 1.00f, 1.00f, 1.f}; // biały

// Placeholder w polu wyszukiwania i "brak wyników" w liście
static constexpr D2D1_COLOR_F CLR_PLACEHOLDER_DARK     = CLR_BACKGROUND_DARK;  // {0.35f, 0.35f, 0.35f, 1.f}
static constexpr D2D1_COLOR_F CLR_PLACEHOLDER_LIGHT    = CLR_BACKGROUND_LIGHT; // {0.50f, 0.50f, 0.50f, 1.f}

// Tło zamkniętego dropdownu (boks wyboru stacji)
static constexpr D2D1_COLOR_F CLR_DROP_BG_DARK         = { 0.22f, 0.22f, 0.26f, 1.f }; // 0.20f, 0.20f, 0.23f, 1.f
static constexpr D2D1_COLOR_F CLR_DROP_BG_LIGHT        = { 0.85f, 0.85f, 0.90f, 1.f }; // 0.97f, 0.97f, 0.99f, 1.f

// Tło rozwiniętej listy stacji
static constexpr D2D1_COLOR_F CLR_LIST_BG_DARK         = CLR_DROP_BG_DARK; // {0.18f, 0.18f, 0.21f, 1.f}
static constexpr D2D1_COLOR_F CLR_LIST_BG_LIGHT        = CLR_DROP_BG_LIGHT; // {0.99f, 0.99f, 1.00f, 1.f}

// Tło przycisków nawigacji [▼] [▲]
static constexpr D2D1_COLOR_F CLR_NAV_BTN_DARK         = CLR_DROP_BG_DARK; // {0.22f, 0.22f, 0.26f, 1.f}
static constexpr D2D1_COLOR_F CLR_NAV_BTN_LIGHT        = CLR_DROP_BG_LIGHT; // {0.85f, 0.85f, 0.90f, 1.f}

// Tło przycisku START/STOP
static constexpr D2D1_COLOR_F CLR_BTNBG_DARK           = CLR_DROP_BG_DARK; // {0.22f, 0.22f, 0.26f, 1.f}
static constexpr D2D1_COLOR_F CLR_BTNBG_LIGHT          = CLR_DROP_BG_LIGHT; // {0.85f, 0.85f, 0.90f, 1.f}

// Tło placeholdera okładki (szary kwadrat gdy brak logo stacji)
static constexpr D2D1_COLOR_F CLR_COVER_BG_DARK        = CLR_DROP_BG_DARK; // {0.22f, 0.22f, 0.25f, 1.f}
static constexpr D2D1_COLOR_F CLR_COVER_BG_LIGHT       = CLR_DROP_BG_LIGHT; // {0.80f, 0.80f, 0.83f, 1.f}

// Podświetlenie (hover) — dynamiczne rozjaśnienie tła (lista stacji, przyciski)
static constexpr float         CLR_HOVER_BRIGHTEN      = 0.08f;

// Cień listy stacji
static constexpr D2D1_COLOR_F CLR_SHADOW_DARK          = {0.00f, 0.00f, 0.00f, 0.45f};
static constexpr D2D1_COLOR_F CLR_SHADOW_LIGHT         = {0.00f, 0.00f, 0.00f, 0.12f};

// Obramowania przycisków i elementów UI
static constexpr D2D1_COLOR_F CLR_BTBORDER_DARK        = {0.25f, 0.25f, 0.28f, 1.f};
static constexpr D2D1_COLOR_F CLR_BTBORDER_LIGHT       = {0.75f, 0.75f, 0.78f, 1.f};

static const wchar_t* WINDOW_CLASS = L"RadioTokarzWnd";
static const wchar_t* WINDOW_TITLE = L"Radio Tokarz 2026";  // Napis w górnej belce

// ── Dark-mode detection ──────────────────────────────────────
using ShouldAppsUseDarkMode_t = BOOL(WINAPI*)();
static ShouldAppsUseDarkMode_t pfnShouldAppsUseDarkMode = nullptr;

static bool IsDarkMode() {
    if (pfnShouldAppsUseDarkMode) return pfnShouldAppsUseDarkMode();
    // Fallback via registry
    DWORD val = 1; DWORD sz = sizeof(val);
    RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &val, &sz);
    return (val == 0);
}

// ============================================================
//  Station
// ============================================================
struct Station {
    std::wstring name;
    std::wstring url;
    std::wstring codec;
    int          bitrate  = 0;
    std::wstring logoUrl;  // URL do logo stacji (opcjonalny); jeśli pusty — próbuje favicon
};

// Fallback built-in stations (used when radio-browser.info unreachable)
static const std::vector<Station> FALLBACK_STATIONS = {
    { L"Eska Rock",           L"https://www.eskarock.pl/data/sites/4/eska-rock.pls", L"MP3", 128, L"" },
    { L"Eska",                L"https://listen.radioapi.eu/eska/mp3/icecast.audio",  L"MP3", 128, L"" },
    { L"RMF FM",              L"https://rs101-krk.rmfstream.pl/RMFFM48",              L"MP3", 128, L"" },
    { L"RMF MAXXX",           L"https://rs201-krk.rmfstream.pl/RMFMAXXX48",           L"MP3", 128, L"" },
    { L"Radio ZET",           L"https://n-22-19.dcs.redcdn.pl/sc/o2/Eurozet/live/audio.livx", L"AAC", 128, L"" },
    { L"Antyradio",           L"https://an.cdn.eurozet.pl/ant-web.mp3",               L"MP3", 128, L"" },
    { L"Radio Nowy Swiat",    L"https://stream.rcs.revma.com/ypqpn0xkp3zuv",          L"AAC", 128, L"" },
    { L"Meloradio",           L"https://n-22-20.dcs.redcdn.pl/sc/o2/Eurozet/live/meloradio.livx", L"AAC", 96, L"" },
    { L"Radio Zlote Przeboje",L"https://n-22-17.dcs.redcdn.pl/sc/o2/Eurozet/live/zlote.livx",     L"AAC", 96, L"" },
    { L"Radio Kampus",        L"https://stream5.nadaje.com:9105/;",                   L"MP3", 128, L"" },
};

// ============================================================
//  Player status
// ============================================================
enum class PlayerStatus { Stop, Buffering, Online, Offline };

static std::wstring StatusText(PlayerStatus s) {
    switch (s) {
    case PlayerStatus::Stop:      return L"online";
    case PlayerStatus::Buffering: return L"buforowanie";
    case PlayerStatus::Online:    return L"odtwarzanie";
    case PlayerStatus::Offline:   return L"offline";
    }
    return L"";
}

// ============================================================
//  Shared state (thread-safe)
// ============================================================
struct SharedState {
    std::mutex              mtx;
    std::condition_variable cv;

    // stations
    std::vector<Station>    stations;
    bool                    stationsReady = false;

    // playback control
    std::atomic<bool>       playing      { false };
    std::atomic<bool>       stopRequested{ false };
    std::atomic<float>      volume       { 1.0f };   // 0..1

    // status
    std::atomic<PlayerStatus> status     { PlayerStatus::Stop };

    // current station index
    std::atomic<int>        stationIdx   { 0 };

    // metadata (protected by mtx)
    std::wstring            metaTitle;   // pełny StreamTitle
    std::wstring            metaFull;    // icy-name (nazwa stacji)
    std::wstring            metaArtist;  // autor (przed " - ")
    std::wstring            metaTrack;   // tytuł (po " - ")
    std::wstring            codecName;
    int                     sampleRate   = 0;
    int                     bitrate      = 0;
    bool                    stereo       = true;

    // VU meters (atomic float pairs)
    std::atomic<float>      vuL{ 0.f }, vuR{ 0.f };
    std::atomic<float>      peakL{ 0.f }, peakR{ 0.f };
};

static SharedState g_state;
static HWND        g_hwnd = nullptr;

static inline bool SafePostMessageTo(HWND hwnd, UINT msg, WPARAM wp = 0, LPARAM lp = 0);

// ============================================================
//  Simple JSON value extractor (no external lib)
// ============================================================
static std::string JsonGetStr(const std::string& json, const std::string& key) {
    auto pos = json.find('"' + key + '"');
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos);
    if (pos == std::string::npos) return {};
    ++pos;
    while (pos < json.size() && isspace((unsigned char)json[pos])) ++pos;
    if (pos >= json.size()) return {};

    if (json[pos] == '"') {
        auto end = json.find('"', pos + 1);
        if (end == std::string::npos) return {};
        return json.substr(pos + 1, end - pos - 1);
    }

    auto end = pos;
    while (end < json.size() && json[end] != ',' && json[end] != '}' &&
           !isspace((unsigned char)json[end])) {
        ++end;
    }
    return json.substr(pos, end - pos);
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(len - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), len);
    return w;
}

// ============================================================
//  Thread: Station loader (radio-browser.info)
// ============================================================
static void StationLoaderThread(HWND hwnd) {
    std::vector<Station> loaded;
    try {

    HINTERNET hSession = WinHttpOpen(L"RadioTokarz/2026",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);

    if (hSession) {
        HINTERNET hConnect = WinHttpConnect(hSession,
            L"de1.api.radio-browser.info", INTERNET_DEFAULT_HTTPS_PORT, 0);

        if (hConnect) {
            auto apiPath = std::format(
                L"/json/stations/bycountrycodeexact/PL?order=clickcount&reverse=true&limit={}&hidebroken=true",
                MAX_STATIONS);
            HINTERNET hRequest = WinHttpOpenRequest(hConnect,
                L"GET",
                apiPath.c_str(),
                nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                WINHTTP_FLAG_SECURE);

            if (hRequest) {
                WinHttpAddRequestHeaders(hRequest,
                    L"Accept: application/json", -1L,
                    WINHTTP_ADDREQ_FLAG_ADD);

                if (WinHttpSendRequest(hRequest,
                    WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                    WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                    WinHttpReceiveResponse(hRequest, nullptr))
                {
                    std::string body;
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                        std::string chunk(avail, '\0');
                        DWORD read = 0;
                        WinHttpReadData(hRequest, chunk.data(), avail, &read);
                        body.append(chunk.data(), read);
                    }

                    // Parse JSON array manually (each station is {...})
                    // Liczymy głębokość nawiasów, aby poprawnie obsłużyć zagnieżdżone {}
                    size_t pos = 0;
                    while ((pos = body.find('{', pos)) != std::string::npos) {
                        int depth = 0;
                        bool inStr = false;
                        size_t end = std::string::npos;
                        for (size_t i = pos; i < body.size(); ++i) {
                            char ch = body[i];
                            if (inStr) {
                                if (ch == '\\') { ++i; continue; } // escape
                                if (ch == '"')  inStr = false;
                            } else {
                                if (ch == '"')  { inStr = true; continue; }
                                if (ch == '{')  ++depth;
                                else if (ch == '}') {
                                    if (--depth == 0) { end = i; break; }
                                }
                            }
                        }
                        if (end == std::string::npos) break;
                        std::string obj = body.substr(pos, end - pos + 1);
                        pos = end + 1;

                        std::string name    = JsonGetStr(obj, "name");
                        std::string url     = JsonGetStr(obj, "url_resolved");
                        if (url.empty()) url = JsonGetStr(obj, "url");
                        std::string codec   = JsonGetStr(obj, "codec");
                        std::string bitStr  = JsonGetStr(obj, "bitrate");

                        if (name.empty() || url.empty()) continue;

                        Station st;
                        st.name    = Utf8ToWide(name);
                        st.url     = Utf8ToWide(url);
                        st.codec   = Utf8ToWide(codec);
                        st.bitrate = 0;
                        if (!bitStr.empty()) {
                            try { st.bitrate = std::stoi(bitStr); } catch (...) {}
                        }
                        loaded.push_back(std::move(st));
                    }
                }
                WinHttpCloseHandle(hRequest);
            }
            WinHttpCloseHandle(hConnect);
        }
        WinHttpCloseHandle(hSession);
    }

    } catch (...) {}

    // Use fallback if nothing loaded
    if (loaded.empty()) {
        loaded = FALLBACK_STATIONS;
    }

    // Put Eska Rock first if present
    auto it = std::find_if(loaded.begin(), loaded.end(),
        [](const Station& s) {
            std::wstring lower = s.name;
            std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
            return lower.find(L"eska rock") != std::wstring::npos;
        });
    if (it != loaded.end() && it != loaded.begin()) {
        std::rotate(loaded.begin(), it, it + 1);
    }

    {
        std::lock_guard lk(g_state.mtx);
        g_state.stations      = std::move(loaded);
        g_state.stationsReady = true;
    }

    SafePostMessageTo(hwnd, WM_STATIONS_LOADED, 0, 0);
}

// ============================================================
//  WASAPI output helper
// ============================================================
class WasapiOutput {
public:
    ~WasapiOutput() { Close(); }

    bool Open(int sampleRate, int channels) {
        Close();
        HRESULT hr;

        IMMDeviceEnumerator* pEnum = nullptr;
        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
            CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
        if (FAILED(hr)) return false;

        IMMDevice* pDevice = nullptr;
        hr = pEnum->GetDefaultAudioEndpoint(eRender, eConsole, &pDevice);
        pEnum->Release();
        if (FAILED(hr)) return false;

        hr = pDevice->Activate(__uuidof(IAudioClient),
            CLSCTX_ALL, nullptr, (void**)&m_client);
        pDevice->Release();
        if (FAILED(hr)) return false;

        WAVEFORMATEX fmt{};
        fmt.wFormatTag      = WAVE_FORMAT_PCM;
        fmt.nChannels       = (WORD)channels;
        fmt.nSamplesPerSec  = sampleRate;
        fmt.wBitsPerSample  = 16;
        fmt.nBlockAlign     = fmt.nChannels * fmt.wBitsPerSample / 8;
        fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;

        hr = m_client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
            20000000LL, 0, &fmt, nullptr);   // 2s buffer
        if (FAILED(hr)) { m_client->Release(); m_client = nullptr; return false; }

        hr = m_client->GetService(__uuidof(IAudioRenderClient),
            (void**)&m_render);
        if (FAILED(hr)) { m_client->Release(); m_client = nullptr; return false; }

        m_client->GetBufferSize(&m_bufferFrames);
        m_sampleRate  = sampleRate;
        m_channels    = channels;
        m_client->Start();
        return true;
    }

    bool Write(const int16_t* pcm, int frames) {
        if (!m_render || !m_client) return false;
        while (frames > 0 && g_state.playing.load() && !g_state.stopRequested.load()) {
            UINT32 padding = 0;
            if (FAILED(m_client->GetCurrentPadding(&padding))) return false;
            UINT32 avail = (padding < m_bufferFrames) ? (m_bufferFrames - padding) : 0;
            if (avail == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }

            int chunkFrames = std::min(frames, (int)avail);
            BYTE* buf = nullptr;
            if (FAILED(m_render->GetBuffer(chunkFrames, &buf))) return false;
            memcpy(buf, pcm, chunkFrames * m_channels * sizeof(int16_t));
            m_render->ReleaseBuffer(chunkFrames, 0);

            pcm += chunkFrames * m_channels;
            frames -= chunkFrames;
        }
        return frames == 0;
    }

    void Close() {
        if (m_client) { m_client->Stop(); }
        if (m_render) { m_render->Release(); m_render = nullptr; }
        if (m_client) { m_client->Release(); m_client = nullptr; }
    }

    int m_sampleRate  = 0;
    int m_channels    = 0;
private:
    IAudioClient*       m_client  = nullptr;
    IAudioRenderClient* m_render  = nullptr;
    UINT32              m_bufferFrames = 0;
};

// ============================================================
//  Thread: Playback (FFmpeg decode + WASAPI)
// ============================================================

// Bezpieczne PostMessage — sprawdza hwnd przed wysłaniem wiadomości.
// Chroni przed edge-case'ami (np. szybkie zamknięcie okna).
static inline bool SafePostMessageTo(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return hwnd && !g_state.stopRequested.load() && IsWindow(hwnd) &&
           PostMessage(hwnd, msg, wp, lp);
}

static void PlaybackThread() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    try {
    while (true) {
        while (!g_state.playing.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (g_state.stopRequested.load()) {
                CoUninitialize();
                return;
            }
        }

        g_state.status = PlayerStatus::Buffering;
        SafePostMessageTo(g_hwnd, WM_STATUS_UPDATE);

        // Get current station URL
        std::wstring wUrl;
        {
            std::lock_guard lk(g_state.mtx);
            if (!g_state.stationsReady || g_state.stations.empty()) {
                g_state.playing = false;
                g_state.status  = PlayerStatus::Offline;
                SafePostMessageTo(g_hwnd, WM_STATUS_UPDATE);
                continue;
            }
            int idx = g_state.stationIdx.load();
            idx = std::clamp(idx, 0, (int)g_state.stations.size() - 1);
            wUrl = g_state.stations[idx].url;
        }

        // Convert URL to UTF-8
        int len = WideCharToMultiByte(CP_UTF8, 0, wUrl.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string url(len - 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, wUrl.c_str(), -1, url.data(), len, nullptr, nullptr);

        // ── FFmpeg open ──────────────────────────────────────
        AVFormatContext* fmtCtx = avformat_alloc_context();
        // Set timeout options
        AVDictionary* opts = nullptr;
        av_dict_set(&opts, "timeout",       "5000000", 0);  // 5s
        av_dict_set(&opts, "reconnect",     "1",       0);
        av_dict_set(&opts, "reconnect_streamed", "1",  0);
        av_dict_set(&opts, "reconnect_delay_max", "5", 0);
        av_dict_set(&opts, "icy",           "1",       0);  // ICY metadata
        av_dict_set(&opts, "user_agent",    "RadioTokarz/2026", 0);

        int ret = avformat_open_input(&fmtCtx, url.c_str(), nullptr, &opts);
        av_dict_free(&opts);

        if (ret < 0) {
            avformat_free_context(fmtCtx);
            g_state.status = PlayerStatus::Offline;
            SafePostMessageTo(g_hwnd, WM_STATUS_UPDATE);
            // Auto-reconnect after 3s if still playing
            for (int i = 0; i < 30 && g_state.playing.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        avformat_find_stream_info(fmtCtx, nullptr);

        // Find audio stream
        int audioStream = -1;
        for (unsigned i = 0; i < fmtCtx->nb_streams; ++i) {
            if (fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                audioStream = (int)i;
                break;
            }
        }
        if (audioStream < 0) {
            avformat_close_input(&fmtCtx);
            g_state.status = PlayerStatus::Offline;
            SafePostMessageTo(g_hwnd, WM_STATUS_UPDATE);
            for (int i = 0; i < 30 && g_state.playing.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        AVCodecParameters* codecPar = fmtCtx->streams[audioStream]->codecpar;
        const AVCodec*     codec    = avcodec_find_decoder(codecPar->codec_id);
        if (!codec) {
            avformat_close_input(&fmtCtx);
            g_state.status = PlayerStatus::Offline;
            SafePostMessageTo(g_hwnd, WM_STATUS_UPDATE);
            for (int i = 0; i < 30 && g_state.playing.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        AVCodecContext*    codecCtx = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(codecCtx, codecPar);
        if (avcodec_open2(codecCtx, codec, nullptr) < 0) {
            avcodec_free_context(&codecCtx);
            avformat_close_input(&fmtCtx);
            g_state.status = PlayerStatus::Offline;
            SafePostMessageTo(g_hwnd, WM_STATUS_UPDATE);
            for (int i = 0; i < 30 && g_state.playing.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        // Update metadata
        {
            std::lock_guard lk(g_state.mtx);
            g_state.codecName   = codec ? Utf8ToWide(avcodec_get_name(codecPar->codec_id)) : L"?";
            g_state.sampleRate  = codecPar->sample_rate;
            g_state.bitrate     = codecPar->bit_rate > 0 ? (int)(codecPar->bit_rate / 1000) : 0;
            g_state.stereo      = (codecPar->ch_layout.nb_channels >= 2);
            // Reset ICY meta — nowy strumień zaczyna bez danych poprzedniej stacji
            g_state.metaTitle.clear();
            g_state.metaArtist.clear();
            g_state.metaTrack.clear();
        }
        SafePostMessageTo(g_hwnd, WM_META_UPDATE);

        // ── Resample to s16 stereo ───────────────────────────
        SwrContext* swr = nullptr;
        AVChannelLayout stereoLayout = AV_CHANNEL_LAYOUT_STEREO;
        swr_alloc_set_opts2(&swr,
            &stereoLayout,         AV_SAMPLE_FMT_S16, 44100,
            &codecCtx->ch_layout,  codecCtx->sample_fmt, codecCtx->sample_rate,
            0, nullptr);
        swr_init(swr);

        WasapiOutput wasapi;
        wasapi.Open(44100, 2);

        // ── Buffer accumulation before playback ─────────────
        // Collect ~BUFFER_SEC seconds of decoded PCM
        std::deque<std::vector<int16_t>> pcmQueue;
        int64_t totalFramesBuffered = 0;
        int64_t framesNeeded = 44100 * BUFFER_SEC;
        bool started = false;

        AVPacket* pkt   = av_packet_alloc();
        AVFrame*  frame = av_frame_alloc();

        // VU smoothing state + timestamped queue
        float vuLsmooth = 0.f, vuRsmooth = 0.f;
        struct VuSample { float l, r; UINT64 timeMs; };
        std::deque<VuSample> vuQueue;

        while (g_state.playing.load() && !g_state.stopRequested.load()) {
            // Check for station change
            {
                std::lock_guard lk(g_state.mtx);
                int idx = g_state.stationIdx.load();
                // If station URL changed, break and restart
                if (!g_state.stations.empty()) {
                    idx = std::clamp(idx, 0, (int)g_state.stations.size() - 1);
                    std::wstring cur = g_state.stations[idx].url;
                    if (cur != wUrl) {
                        g_state.metaTitle.clear();
                        g_state.metaArtist.clear();
                        g_state.metaTrack.clear();
                        break;
                    }
                }
            }

            ret = av_read_frame(fmtCtx, pkt);
            if (ret == AVERROR_EOF || ret == AVERROR(ECONNRESET)) {
                break;
            }
            if (ret < 0) {
                av_packet_unref(pkt);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }

            // ── ICY Metadata — czytaj po każdym pakiecie ────
            // FFmpeg aktualizuje metadata strumienia w trakcie odtwarzania
            {
                // Próbuj z fmtCtx->metadata
                AVDictionaryEntry* e = nullptr;
                std::string icyStr;

                // Klucze ICY jakie FFmpeg może ustawić
                const char* keys[] = {
                    "StreamTitle", "icy-title", "Title",
                    "StreamUrl",   "icy-url",   nullptr
                };
                for (int k = 0; keys[k]; ++k) {
                    e = av_dict_get(fmtCtx->metadata, keys[k], nullptr, 0);
                    if (e && e->value && e->value[0]) { icyStr = e->value; break; }
                }

                // Jeśli nie ma w fmtCtx — szukaj w metadata strumienia audio
                if (icyStr.empty() && audioStream >= 0) {
                    for (int k = 0; keys[k]; ++k) {
                        e = av_dict_get(
                            fmtCtx->streams[audioStream]->metadata,
                            keys[k], nullptr, 0);
                        if (e && e->value && e->value[0]) { icyStr = e->value; break; }
                    }
                }

                if (!icyStr.empty() && g_state.playing.load()) {
                    std::wstring full = Utf8ToWide(icyStr);
                    std::lock_guard lk(g_state.mtx);
                    if (full != g_state.metaTitle && g_state.playing.load()) {
                        g_state.metaTitle = full;
                        // Separatory w kolejności priorytetu:
                        // " - "  (spacja-minus-spacja)     — najczęstszy ICY
                        // " \u2013 " (spacja-półpauza-spacja) — en dash
                        // " \u2014 " (spacja-pauza-spacja)    — em dash
                        // " / "  (spacja-ukośnik-spacja)   — rzadszy wariant
                        struct Sep { const wchar_t* str; size_t len; };
                        static const Sep seps[] = {
                            { L" - ",       3 },
                            { L" \u2013 ", 3 },   // en dash
                            { L" \u2014 ", 3 },   // em dash
                            { L" / ",       3 },
                        };
                        bool found = false;
                        for (auto& sep : seps) {
                            auto pos = full.find(sep.str);
                            if (pos != std::wstring::npos) {
                                g_state.metaArtist = full.substr(0, pos);
                                g_state.metaTrack  = full.substr(pos + sep.len);
                                found = true;
                                break;
                            }
                        }
                        if (!found) {
                            g_state.metaArtist = L"";
                            g_state.metaTrack  = full;
                        }
                        SafePostMessageTo(g_hwnd, WM_META_UPDATE);
                    }
                }

                // icy-name → nazwa stacji ze strumienia
                e = av_dict_get(fmtCtx->metadata, "icy-name", nullptr, 0);
                if (!e) e = av_dict_get(fmtCtx->metadata, "IcyName", nullptr, 0);
                if (e && e->value && e->value[0]) {
                    std::lock_guard lk(g_state.mtx);
                    g_state.metaFull = Utf8ToWide(std::string(e->value));
                }
            }

            if (pkt->stream_index != audioStream) {
                av_packet_unref(pkt);
                continue;
            }

            avcodec_send_packet(codecCtx, pkt);
            av_packet_unref(pkt);

            while (avcodec_receive_frame(codecCtx, frame) == 0) {
                // Resample
                int outSamples = swr_get_out_samples(swr, frame->nb_samples);
                std::vector<int16_t> pcm(outSamples * 2);
                uint8_t* outBuf = reinterpret_cast<uint8_t*>(pcm.data());
                int got = swr_convert(swr,
                    &outBuf, outSamples,
                    (const uint8_t**)frame->data, frame->nb_samples);
                if (got > 0) {
                    pcm.resize(got * 2);
                    totalFramesBuffered += got;

                    if (!started && totalFramesBuffered >= framesNeeded) {
                        started = true;
                        g_state.status = PlayerStatus::Online;
                        SafePostMessageTo(g_hwnd, WM_STATUS_UPDATE);
                    }

                    pcmQueue.push_back(std::move(pcm));
                    if (started) {
                        // Drain queue in decode order, including the chunk that
                        // crossed the startup-buffer threshold.
                        while (!pcmQueue.empty() &&
                               g_state.playing.load() &&
                               !g_state.stopRequested.load()) {
                            auto& chunk = pcmQueue.front();
                            int chunkFrames = (int)(chunk.size() / 2);

                            float vol = g_state.volume.load();
                            for (auto& s : chunk)
                                s = (int16_t)std::clamp((float)s * vol, -32768.f, 32767.f);

                            // Pomiar peak PRZED Write — timestamp przypisany po Write
                            float peakL = 0.f, peakR = 0.f;
                            for (int i = 0; i < chunkFrames; ++i) {
                                float l = std::abs((float)chunk[i * 2    ] / 32768.f);
                                float r = std::abs((float)chunk[i * 2 + 1] / 32768.f);
                                if (l > peakL) peakL = l;
                                if (r > peakR) peakR = r;
                            }

                            if (!wasapi.Write(chunk.data(), chunkFrames))
                                break;

                            // Zapisz próbkę z chwilą wysłania do WASAPI
                            UINT64 nowMs = GetTickCount64();
                            vuQueue.push_back({ peakL, peakR, nowMs });

                            // Wyświetl próbki starsze niż VU_DISPLAY_DELAY_MS
                            {
                                auto meterShape = [](float p) {
                                    return std::clamp(std::pow(std::clamp(p, 0.f, 1.f), VU_SHAPE_EXP) * VU_SHAPE_GAIN, 0.f, 1.f);
                                };
                                auto followMeter = [](float cur, float tgt) {
                                    float k = (tgt > cur) ? VU_ATTACK : VU_DECAY;
                                    return cur + (tgt - cur) * k;
                                };
                                while (!vuQueue.empty() &&
                                       (nowMs - vuQueue.front().timeMs) >= VU_DISPLAY_DELAY_MS) {
                                    auto& s = vuQueue.front();
                                    vuLsmooth = followMeter(vuLsmooth, meterShape(s.l));
                                    vuRsmooth = followMeter(vuRsmooth, meterShape(s.r));
                                    g_state.vuL = vuLsmooth;
                                    g_state.vuR = vuRsmooth;
                                    vuQueue.pop_front();
                                }
                            }
                            pcmQueue.pop_front();
                        }
                    }
                }
                av_frame_unref(frame);
            }

        }

        // Cleanup
        av_packet_free(&pkt);
        av_frame_free(&frame);
        swr_free(&swr);
        avcodec_free_context(&codecCtx);
        avformat_close_input(&fmtCtx);
        wasapi.Close();

        // Reset VU
        g_state.vuL = g_state.vuR = 0.f;
        g_state.peakL = g_state.peakR = 0.f;

        if (!g_state.playing.load()) {
            g_state.status = PlayerStatus::Stop;
            SafePostMessageTo(g_hwnd, WM_STATUS_UPDATE);
        }
    }
    } catch (...) {
        // Nieoczekiwany wyjątek — ustaw offline i zakończ wątek
        g_state.playing = false;
        g_state.status  = PlayerStatus::Offline;
        SafePostMessageTo(g_hwnd, WM_STATUS_UPDATE);
    }
    CoUninitialize();
}

// ============================================================
//  Thread: Online checker — cykliczny, co 30s, tylko gdy radio nie gra
//  Sprawdza rzeczywiste połączenie TCP z serwerem aktualnie wybranej stacji.
// ============================================================
static void OnlineCheckerThread(HWND hwnd) {
    // Pomocnicza: parsuj wstring URL → {host, port, isHttps}
    auto ParseWUrl = [](const std::wstring& url,
                        std::wstring& outHost,
                        INTERNET_PORT& outPort,
                        bool& outHttps) -> bool
    {
        outHttps = (url.find(L"https://") == 0);
        auto after = url.find(L"://");
        if (after == std::wstring::npos) return false;
        after += 3;
        auto slash = url.find(L'/', after);
        std::wstring hostPort = (slash != std::wstring::npos)
            ? url.substr(after, slash - after)
            : url.substr(after);
        // Obsłuż opcjonalny port w URL (host:port)
        auto colon = hostPort.find(L':');
        if (colon != std::wstring::npos) {
            outHost = hostPort.substr(0, colon);
            try { outPort = (INTERNET_PORT)std::stoi(hostPort.substr(colon + 1)); }
            catch (...) { outPort = outHttps ? INTERNET_DEFAULT_HTTPS_PORT
                                              : INTERNET_DEFAULT_HTTP_PORT; }
        } else {
            outHost = hostPort;
            outPort = outHttps ? INTERNET_DEFAULT_HTTPS_PORT
                               : INTERNET_DEFAULT_HTTP_PORT;
        }
        return !outHost.empty();
    };

    // Pomocnicza: wyślij HEAD do hosta stacji, zwróć true jeśli serwer odpowiedział
    auto CheckStation = [&](const std::wstring& url) -> bool
    {
        std::wstring host;
        INTERNET_PORT port;
        bool isHttps;
        if (!ParseWUrl(url, host, port, isHttps)) return false;

        bool reachable = false;
        HINTERNET hSess = WinHttpOpen(L"RadioTokarz/2026 checker",
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
        if (!hSess) return false;

        DWORD dwTimeout = 5000;
        WinHttpSetOption(hSess, WINHTTP_OPTION_CONNECT_TIMEOUT,  &dwTimeout, sizeof(dwTimeout));
        WinHttpSetOption(hSess, WINHTTP_OPTION_RECEIVE_TIMEOUT,  &dwTimeout, sizeof(dwTimeout));
        WinHttpSetOption(hSess, WINHTTP_OPTION_SEND_TIMEOUT,     &dwTimeout, sizeof(dwTimeout));

        HINTERNET hConn = WinHttpConnect(hSess, host.c_str(), port, 0);
        if (hConn) {
            DWORD flags = isHttps ? WINHTTP_FLAG_SECURE : 0;
            HINTERNET hReq = WinHttpOpenRequest(hConn, L"HEAD",
                L"/", nullptr, WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
            if (hReq) {
                // Wyłącz weryfikację certyfikatu — streamy często mają self-signed
                DWORD secFlags = SECURITY_FLAG_IGNORE_CERT_CN_INVALID  |
                                 SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                                 SECURITY_FLAG_IGNORE_UNKNOWN_CA;
                WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS,
                    &secFlags, sizeof(secFlags));

                if (WinHttpSendRequest(hReq,
                        WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                        nullptr, 0, 0, 0) &&
                    WinHttpReceiveResponse(hReq, nullptr))
                {
                    reachable = true;  // serwer odpowiedział — połączenie możliwe
                }
                WinHttpCloseHandle(hReq);
            }
            WinHttpCloseHandle(hConn);
        }
        WinHttpCloseHandle(hSess);
        return reachable;
    };

    static constexpr int CHECK_INTERVAL_MS = 30000;  // 30 sekund
    static constexpr int SLEEP_SLICE_MS    = 100;    // ziarnistość pętli

    // Pierwsze sprawdzenie po krótkim opóźnieniu (stacje mogą jeszcze się ładować)
    std::this_thread::sleep_for(std::chrono::milliseconds(800));

    int elapsed = CHECK_INTERVAL_MS;  // wymuś sprawdzenie od razu na starcie

    while (!g_state.stopRequested.load()) {
        if (elapsed >= CHECK_INTERVAL_MS) {
            elapsed = 0;

            // Sprawdzaj tylko gdy radio nie gra
            if (!g_state.playing.load()) {
                std::wstring wUrl;
                {
                    std::lock_guard lk(g_state.mtx);
                    if (!g_state.stations.empty()) {
                        int idx = std::clamp(g_state.stationIdx.load(), 0,
                            (int)g_state.stations.size() - 1);
                        wUrl = g_state.stations[idx].url;
                    }
                }

                if (!wUrl.empty() && !g_state.playing.load()) {
                    bool online = false;
                    try { online = CheckStation(wUrl); } catch (...) {}

                    // Aktualizuj status tylko jeśli radio nadal nie gra
                    if (!g_state.playing.load()) {
                        g_state.status = online ? PlayerStatus::Stop
                                                : PlayerStatus::Offline;
                        SafePostMessageTo(hwnd, WM_STATUS_UPDATE, 0, 0);
                    }
                }
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(SLEEP_SLICE_MS));
        elapsed += SLEEP_SLICE_MS;
    }
}


// ============================================================
//  DirectWrite — ładowanie czcionki z pamięci (bez plików tymczas.)
//  Implementacja 3 interfejsów COM wymaganych przez DWrite:
//    MemFontFileStream     — strumień danych czcionki
//    MemFontFileLoader     — tworzy strumienie dla DWrite
//    MemFontCollLoader     — tworzy kolekcję z jednego pliku w RAM
// ============================================================

// ── Strumień: dostarcza bajty czcionki z bufora w pamięci ────────────────────
class MemFontFileStream : public IDWriteFontFileStream {
    const void* m_data;
    UINT64      m_size;
    LONG        m_ref = 1;
public:
    MemFontFileStream(const void* data, UINT64 size)
        : m_data(data), m_size(size) {}

    // IUnknown
    ULONG STDMETHODCALLTYPE AddRef()  override { return InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileStream))
            { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }

    // IDWriteFontFileStream
    HRESULT STDMETHODCALLTYPE ReadFileFragment(
        const void** fragment, UINT64 offset, UINT64 size,
        void** ctx) override
    {
        if (offset + size > m_size) return E_FAIL;
        *fragment = static_cast<const BYTE*>(m_data) + offset;
        *ctx = nullptr;
        return S_OK;
    }
    void STDMETHODCALLTYPE ReleaseFileFragment(void*) override {}
    HRESULT STDMETHODCALLTYPE GetFileSize(UINT64* size) override
        { *size = m_size; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetLastWriteTime(UINT64* t) override
        { *t = 0; return E_NOTIMPL; }
};

// ── Loader pliku: tworzy MemFontFileStream na żądanie DWrite ─────────────────
class MemFontFileLoader : public IDWriteFontFileLoader {
    const void* m_data;
    UINT64      m_size;
    LONG        m_ref = 1;
public:
    MemFontFileLoader(const void* data, UINT64 size)
        : m_data(data), m_size(size) {}

    ULONG STDMETHODCALLTYPE AddRef()  override { return InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileLoader))
            { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE CreateStreamFromKey(
        const void*, UINT32, IDWriteFontFileStream** stream) override
    {
        *stream = new MemFontFileStream(m_data, m_size);
        return S_OK;
    }
};

// ── Enumerator: iteruje po jednym pliku czcionki ─────────────────────────────
class MemFontFileEnumerator : public IDWriteFontFileEnumerator {
    IDWriteFactory*     m_factory;
    MemFontFileLoader*  m_loader;
    IDWriteFontFile*    m_file   = nullptr;
    bool                m_done  = false;
    LONG                m_ref   = 1;
public:
    MemFontFileEnumerator(IDWriteFactory* f, MemFontFileLoader* l)
        : m_factory(f), m_loader(l) { m_factory->AddRef(); m_loader->AddRef(); }
    ~MemFontFileEnumerator() {
        if (m_file)    m_file->Release();
        if (m_loader)  m_loader->Release();
        if (m_factory) m_factory->Release();
    }

    ULONG STDMETHODCALLTYPE AddRef()  override { return InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileEnumerator))
            { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE MoveNext(BOOL* hasFile) override {
        if (m_done) { *hasFile = FALSE; return S_OK; }
        m_done = true;
        // Klucz może być dowolny — używamy wskaźnika loadera jako unikalnego ID
        HRESULT hr = m_factory->CreateCustomFontFileReference(
            &m_loader, sizeof(m_loader), m_loader, &m_file);
        *hasFile = SUCCEEDED(hr) ? TRUE : FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentFontFile(IDWriteFontFile** file) override {
        if (!m_file) return E_FAIL;
        *file = m_file; m_file->AddRef(); return S_OK;
    }
};

// ── Loader kolekcji: tworzony raz, rejestrowany w IDWriteFactory ─────────────
class MemFontCollLoader : public IDWriteFontCollectionLoader {
    const void* m_data;
    UINT64      m_size;
    LONG        m_ref = 1;
public:
    MemFontCollLoader(const void* data, UINT64 size)
        : m_data(data), m_size(size) {}

    ULONG STDMETHODCALLTYPE AddRef()  override { return InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontCollectionLoader))
            { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE CreateEnumeratorFromKey(
        IDWriteFactory* factory, const void*, UINT32,
        IDWriteFontFileEnumerator** enumerator) override
    {
        auto* loader = new MemFontFileLoader(m_data, m_size);
        HRESULT hr = factory->RegisterFontFileLoader(loader);
        if (FAILED(hr) && hr != DWRITE_E_ALREADYREGISTERED)
            { loader->Release(); return hr; }
        *enumerator = new MemFontFileEnumerator(factory, loader);
        loader->Release();
        return S_OK;
    }
};

// ============================================================
//  Direct2D Renderer
// ============================================================
struct Theme {
    D2D1_COLOR_F bg;
    D2D1_COLOR_F panel;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F border;
    D2D1_COLOR_F meterBg;
    D2D1_COLOR_F meterFg;
    D2D1_COLOR_F sliderTrack;
    D2D1_COLOR_F sliderThumb;
    D2D1_COLOR_F btnBg;
};

static Theme DarkTheme() {
    return {
        .bg          = CLR_BACKGROUND_DARK,
        .panel       = CLR_NAV_BTN_DARK,
        .accent      = CLR_ACCENT_FONT_DARK,
        .border      = CLR_BTBORDER_DARK,
        .meterBg     = {0.50f, 0.50f, 0.52f, 1.f}, // {0.20f, 0.20f, 0.22f, 1.f}
        .meterFg     = CLR_ACCENT_FONT_DARK,
        .sliderTrack = {0.22f, 0.22f, 0.25f, 1.f},
        .sliderThumb = CLR_ACCENT_FONT_DARK,
        .btnBg       = CLR_BTNBG_DARK,
    };
}

static Theme LightTheme() {
    return {
        .bg          = CLR_BACKGROUND_LIGHT,
        .panel       = CLR_NAV_BTN_LIGHT,
        .accent      = CLR_ACCENT_FONT_LIGHT,
        .border      = CLR_BTBORDER_LIGHT,
        .meterBg     = CLR_NAV_BTN_LIGHT,  //  {0.82f, 0.84f, 0.86f, 1.f}
        .meterFg     = CLR_ACCENT_FONT_LIGHT,
        .sliderTrack = {0.80f, 0.80f, 0.84f, 1.f},
        .sliderThumb = CLR_ACCENT_FONT_LIGHT,
        .btnBg       = CLR_BTNBG_LIGHT,
    };
}
// ============================================================
//  Application window state
// ============================================================
struct AppWindow {
    // D2D
    ID2D1Factory*           d2dFactory   = nullptr;
    ID2D1HwndRenderTarget*  rt           = nullptr;
    IDWriteFactory*         dwFactory    = nullptr;
    IDWriteTextFormat*      fntTitle     = nullptr;
    IDWriteTextFormat*      fntMedium    = nullptr;
    IDWriteTextFormat*      fntSmall     = nullptr;
    IDWriteTextFormat*      fntClock     = nullptr;
    IDWriteTextFormat*      fntDate      = nullptr;
    IDWriteTextFormat*      fntMetaArtist= nullptr;
    IDWriteTextFormat*      fntMetaTrack = nullptr;
    // Kolekcja czcionki DSEG7 załadowanej z zasobu (DirectWrite native)
    IDWriteFontCollection*  fontCollDSEG  = nullptr;
    MemFontCollLoader*      fontLoaderDSEG = nullptr;

    // Brushes (recreated per frame colour)
    ID2D1SolidColorBrush*   brush        = nullptr;

    // VU meter — per-segment timestamps (render-thread only, bez atomics)
    static constexpr int VU_SEGMENTS = 20;
    UINT64  vuSegTimeL[VU_SEGMENTS] = {};   // kanał L
    UINT64  vuSegTimeR[VU_SEGMENTS] = {};   // kanał R

    // Slider drag
    bool    sliderDragging = false;
    float   sliderVal      = 1.0f;

    // Slider position/size (set during render, used for hit testing)
    float   sliderX        = 0.f;
    float   sliderY        = 0.f;
    float   sliderW        = 0.f;
    float   sliderH        = 4.f;

    // ── D2D Dropdown (replaces native combo) ─────────────────
    bool    dropOpen       = false;   // czy lista rozwinięta
    int     dropHover      = -1;      // podświetlony element
    bool    dropBoxHover   = false;   // hover na zamkniętym boksie dropdownu
    int     dropScroll     = 0;       // pierwsza widoczna pozycja
    static constexpr int DROP_VISIBLE = 8;
    static constexpr float DROP_X      = 10.f;
    static constexpr float DROP_Y      = 6.f;
    static constexpr float DROP_W      = 260.f;
    static constexpr float DROP_H      = 24.f;
    static constexpr float DROP_ITEM_H = 22.f;

    // Stations loaded
    bool    stationsPopulated = false;

    // Buffering countdown
    ULONGLONG bufferStartMs = 0;

    // Dark mode cached
    bool    darkMode = false;

    // Button hover
    bool    btnHover     = false;
    RECT    btnRect      = {};

    // Nav buttons (prev/next station)
    bool    btnPrevHover = false;
    bool    btnNextHover = false;
    RECT    btnPrevRect  = {};
    RECT    btnNextRect  = {};

    // Dropdown hit-test rects (plain floats zamiast D2D1_RectF)
    float dropRectL=0,dropRectT=0,dropRectR=0,dropRectB=0;
    float dropListL=0,dropListT=0,dropListR=0,dropListB=0;

    // Dropdown scrollbar drag
    bool  dropSbDragging  = false;
    float dropSbDragOriginY = 0.f;  // Y myszy w momencie kliknięcia
    int   dropSbDragOriginScroll = 0;

    // Dropdown search/filter
    std::wstring     dropFilter;
    std::vector<int> dropFiltered;
    bool             dropCursorVisible = true;

    struct ScrollTextState {
        std::wstring text;
        ULONGLONG    startMs = 0;
    };
    ScrollTextState artistScroll;
    ScrollTextState trackScroll;

    // ── Cover art ────────────────────────────────────────────
    IWICImagingFactory*  wicFactory   = nullptr;
    ID2D1Bitmap*         coverBitmap  = nullptr;

    // Logo stacji — wyświetlane gdy brak okładki albumu
    ID2D1Bitmap*         logoBitmap   = nullptr;   // aktualnie wyświetlane logo
    std::atomic<uint32_t> logoToken   { 0 };       // anulowanie przestarzałych wątków
    int                  logoStationIdx = -1;       // dla której stacji jest logoBitmap
    ULONGLONG            logoShownAt  = 0;          // GetTickCount64() gdy logo zostało załadowane
    static constexpr ULONGLONG LOGO_MIN_MS = 3000; // min. czas wyświetlania logo przed okładką (ms)
    // Cache: indeks stacji → bajty obrazka (pobrane raz, trzymane w pamięci)
    std::map<int, std::vector<BYTE>> logoCache;
    std::mutex           logoCacheMtx;
    std::atomic<uint32_t> coverToken{ 0 };   // inkrementowany przy każdej zmianie utworu

    // Dekoduje surowe bajty JPEG/PNG → ID2D1Bitmap (wywołać z wątku UI po odebraniu WM_COVER_READY)
    ID2D1Bitmap* DecodeCoverBitmap(const std::vector<BYTE>& data)
    {
        if (!wicFactory || !rt || data.empty()) return nullptr;

        IWICStream* stream = nullptr;
        if (FAILED(wicFactory->CreateStream(&stream))) return nullptr;
        HRESULT hr = stream->InitializeFromMemory(
            const_cast<BYTE*>(data.data()), (DWORD)data.size());
        if (FAILED(hr)) {
            stream->Release();
            return nullptr;
        }

        IWICBitmapDecoder* decoder = nullptr;
        hr = wicFactory->CreateDecoderFromStream(stream, nullptr,
            WICDecodeMetadataCacheOnLoad, &decoder);
        stream->Release();
        if (FAILED(hr) || !decoder) return nullptr;

        IWICBitmapFrameDecode* frame = nullptr;
        hr = decoder->GetFrame(0, &frame);
        decoder->Release();
        if (FAILED(hr) || !frame) return nullptr;

        IWICFormatConverter* conv = nullptr;
        hr = wicFactory->CreateFormatConverter(&conv);
        if (FAILED(hr) || !conv) {
            frame->Release();
            return nullptr;
        }
        hr = conv->Initialize(frame, GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0,
            WICBitmapPaletteTypeCustom);
        frame->Release();
        if (FAILED(hr)) {
            conv->Release();
            return nullptr;
        }

        ID2D1Bitmap* bmp = nullptr;
        hr = rt->CreateBitmapFromWicBitmap(conv, nullptr, &bmp);
        conv->Release();
        return SUCCEEDED(hr) ? bmp : nullptr;
    }

    // ════════════════════════════════════════════════════════════════════════
    //  LoadLogoFromResource — ładuje logo bundlowane w EXE jako zasób RCDATA
    //  Zwraca bajty PNG gotowe do dekodowania przez WIC (tak samo jak dane z sieci)
    //  Nie wymaga alokacji — dane żyją w segmencie zasobów procesu.
    // ════════════════════════════════════════════════════════════════════════
    static std::vector<BYTE> LoadLogoFromResource(int resourceId)
    {
        HMODULE hMod  = GetModuleHandle(nullptr);
        HRSRC   hRes  = FindResource(hMod, MAKEINTRESOURCE(resourceId), RT_RCDATA);
        if (!hRes)  return {};
        HGLOBAL hGlob = LoadResource(hMod, hRes);
        if (!hGlob) return {};
        DWORD   size  = SizeofResource(hMod, hRes);
        void*   ptr   = LockResource(hGlob);
        if (!ptr || size == 0) return {};
        return std::vector<BYTE>(
            static_cast<BYTE*>(ptr),
            static_cast<BYTE*>(ptr) + size);
    }

    // ════════════════════════════════════════════════════════════════════════
    //  FetchLogoAsync — pobiera logo stacji gdy brak okładki albumu
    //  Kolejność: 0. bundlowany zasób EXE (natychmiastowe, offline)
    //             1. logoUrl z definicji stacji
    //             2. Google Favicon API
    //             3. Clearbit Logo API
    //             4. favicon.ico ze strony stacji
    //  Wynik cachowany — dana stacja pobierana tylko raz przez cały czas działania
    // ════════════════════════════════════════════════════════════════════════
    void FetchLogoAsync(HWND hwnd, int stationIdx)
    {
        // Sprawdź cache — jeśli już pobrane, zdekoduj od razu
        {
            std::lock_guard lk(logoCacheMtx);
            auto it = logoCache.find(stationIdx);
            if (it != logoCache.end()) {
                // Dane w cache — dekoduj i wyślij do UI bezpośrednio
                auto* data = new std::vector<BYTE>(it->second);
                uint32_t tok = ++logoToken;
                if (!SafePostMessageTo(hwnd, WM_LOGO_READY,
                    (WPARAM)((uint64_t)tok | ((uint64_t)stationIdx << 32)),
                    (LPARAM)data)) {
                    delete data;
                }
                return;
            }
        }

        // ── ŹRÓDŁO 0: Bundlowane logo z zasobów EXE ─────────────────────────
        // Sprawdzane PRZED startem wątku sieciowego — jeśli trafione,
        // internet nie jest odpytywany w ogóle (brak ryzyka nadpisania).
        // Mapowanie: fragment nazwy stacji (lowercase) → ID zasobu RCDATA.
        //
        // Jak dodać kolejną stację:
        //   1. Wrzuć plik PNG do katalogu logos_src/
        //   2. Dodaj wpis w resources.rc:
        //        302 RCDATA "logos_src/rmffm.png"
        //   3. Dodaj #define IDR_LOGO_RMFFM 302 przy innych Resource IDs
        //   4. Dodaj wiersz w BUNDLED_LOGOS[] poniżej
        {
            struct LogoEntry { const wchar_t* nameFragment; int resourceId; };
            static const LogoEntry BUNDLED_LOGOS[] = {
                { L"polskie radio kierowcow", IDR_LOGO_POLSKIE_RADIO_KIEROWCOW },  // 21
                { L"akademickie radio luz",   IDR_LOGO_AKADEMICKIE_RADIO_LUZ   },  // 19
                { L"polskie radio czworka",   IDR_LOGO_POLSKIE_RADIO_CZWORKA   },  // 19
                { L"polskie radio jedynka",   IDR_LOGO_POLSKIE_RADIO_JEDYNKA   },  // 19
                { L"radio wroclaw kultura",   IDR_LOGO_RADIO_WROCLAW_KULTURA   },  // 19
                { L"polskie radio chopin",    IDR_LOGO_POLSKIE_RADIO_CHOPIN    },  // 18
                { L"polskie radio dwojka",    IDR_LOGO_POLSKIE_RADIO_DWOJKA    },  // 18
                { L"polskie radio trojka",    IDR_LOGO_POLSKIE_RADIO_TROJKA    },  // 18
                { L"radio szczecin extra",    IDR_LOGO_RADIO_SZCZECIN_EXTRA    },  // 18
                { L"twoja polska stacja",     IDR_LOGO_TWOJA_POLSKA_STACJA     },  // 17
                { L"radio echo chicago",      IDR_LOGO_RADIO_ECHO_CHICAGO      },  // 16
                { L"radio zielona gora",      IDR_LOGO_RADIO_ZIELONA_GORA      },  // 16
                { L"bezpieczna podroz",       IDR_LOGO_BEZPIECZNA_PODROZ       },  // 16
                { L"polskie radio pik",       IDR_LOGO_POLSKIE_RADIO_PIK       },  // 15
                { L"radio kielce folk",       IDR_LOGO_RADIO_KIELCE_FOLK_RADIO },  // 15
                { L"rock radio polska",       IDR_LOGO_ROCK_RADIO_POLSKA       },  // 15
                { L"radio bartoszyce",        IDR_LOGO_RADIO_BARTOSZYCE        },  // 15
                { L"off radio krakow",        IDR_LOGO_OFF_RADIO_KRAKOW        },  // 14
                { L"polskie radio 24",        IDR_LOGO_POLSKIE_RADIO_24        },  // 14
                { L"radio dla ciebie",        IDR_LOGO_RADIO_DLA_CIEBIE_RDC    },  // 14
                { L"radio kierowcow",         IDR_LOGO_POLSKIE_RADIO_KIEROWCOW },  // 14
                { L"radio andrychow",         IDR_LOGO_RADIO_ANDRYCHOW         },  // 14
                { L"radio bogatynia",         IDR_LOGO_RADIO_BOGATYNIA_1048    },  // 14
                { L"radio jutrzenka",         IDR_LOGO_RADIO_JUTRZENKA         },  // 14
                { L"radio ostrowiec",         IDR_LOGO_RADIO_OSTROWIEC         },  // 14
                { L"radio sochaczew",         IDR_LOGO_RADIO_SOCHACZEW         },  // 14
                { L"radio czworka",           IDR_LOGO_POLSKIE_RADIO_CZWORKA   },  // 13
                { L"radio dwojka",            IDR_LOGO_POLSKIE_RADIO_DWOJKA    },  // 13
                { L"radio jedynka",           IDR_LOGO_POLSKIE_RADIO_JEDYNKA   },  // 13
                { L"radio trojka",            IDR_LOGO_POLSKIE_RADIO_TROJKA    },  // 13
                { L"muzyczne radio",          IDR_LOGO_MUZYCZNE_RADIO          },  // 13
                { L"aniol beskidow",          IDR_LOGO_RADIO_ANIOL_BESKIDOW    },  // 13
                { L"radio dzieciom",          IDR_LOGO_RADIO_DZIECIOM          },  // 13
                { L"radio imperium",          IDR_LOGO_RADIO_IMPERIUM          },  // 13
                { L"radio muzyczne",          IDR_LOGO_RADIO_MUZYCZNE          },  // 13
                { L"radio nadzieja",          IDR_LOGO_RADIO_NADZIEJA_1036     },  // 13
                { L"radio odolanow",          IDR_LOGO_RADIO_ODOLANOW          },  // 13
                { L"radio victoria",          IDR_LOGO_RADIO_VICTORIA          },  // 13
                { L"radio wrzesnia",          IDR_LOGO_RADIO_WRZESNIA          },  // 13
                { L"zlote przeboje",          IDR_LOGO_RADIO_ZLOTE_PRZEBOJE    },  // 13
                { L"radio akadera",           IDR_LOGO_RADIO_AKADERA           },  // 12
                { L"radio bogoria",           IDR_LOGO_RADIO_BOGORIA           },  // 12
                { L"radio centrum",           IDR_LOGO_RADIO_CENTRUM           },  // 12
                { L"radio express",           IDR_LOGO_RADIO_EXPRESS           },  // 12
                { L"radio gniezno",           IDR_LOGO_RADIO_GNIEZNO           },  // 12
                { L"radio kaszebe",           IDR_LOGO_RADIO_KASZEBE           },  // 12
                { L"radio piekary",           IDR_LOGO_RADIO_PIEKARY           },  // 12
                { L"radio profeto",           IDR_LOGO_RADIO_PROFETO           },  // 12
                { L"radio rodzina",           IDR_LOGO_RADIO_RODZINA           },  // 12
                { L"radio silesia",           IDR_LOGO_RADIO_SILESIA_962       },  // 12
                { L"radio vanessa",           IDR_LOGO_RADIO_VANESSA           },  // 12
                { L"radio weekend",           IDR_LOGO_RADIO_WEEKEND           },  // 12
                { L"niepokalanow",            IDR_LOGO_RADIO_NIEPOKALANOW      },  // 12
                { L"radio opole 2",           IDR_LOGO_RADIO_OPOLE_2           },  // 11
                { L"radio kampus",            IDR_LOGO_RADIO_KAMPUS_971_FM     },  // 11
                { L"radio leliwa",            IDR_LOGO_RADIO_LELIWA            },  // 11
                { L"radio lublin",            IDR_LOGO_RADIO_LUBLIN            },  // 11
                { L"radio maryja",            IDR_LOGO_RADIO_MARYJA            },  // 11
                { L"radio opatow",            IDR_LOGO_RADIO_OPATOW            },  // 11
                { L"radio parada",            IDR_LOGO_RADIO_PARADA            },  // 11
                { L"radio plonsk",            IDR_LOGO_RADIO_PLONSK            },  // 11
                { L"radio pogoda",            IDR_LOGO_RADIO_POGODA            },  // 11
                { L"radio rekord",            IDR_LOGO_RADIO_REKORD            },  // 11
                { L"radio slupsk",            IDR_LOGO_RADIO_SLUPSK            },  // 11
                { L"radio strefa",            IDR_LOGO_RADIO_STREFA_FM         },  // 11
                { L"radio sudety",            IDR_LOGO_RADIO_SUDETY_24         },  // 11
                { L"radio zachod",            IDR_LOGO_RADIO_ZACHOD            },  // 11
                { L"rewal stacja",            IDR_LOGO_REWALSTACJA             },  // 11
                { L"trendy radio",            IDR_LOGO_TRENDY_RADIO            },  // 11
                { L"rewalstacja",             IDR_LOGO_REWALSTACJA             },  // 11
                { L"disco radio",             IDR_LOGO_DISCO_RADIO             },  // 10
                { L"nasze radio",             IDR_LOGO_NASZE_RADIO             },  // 10
                { L"radio afera",             IDR_LOGO_RADIO_AFERA             },  // 10
                { L"radio disco",             IDR_LOGO_RADIO_DISCO             },  // 10
                { L"radio emaus",             IDR_LOGO_RADIO_EMAUS             },  // 10
                { L"radio freee",             IDR_LOGO_RADIO_FREEE             },  // 10
                { L"radio hobby",             IDR_LOGO_RADIO_HOBBY             },  // 10
                { L"radio index",             IDR_LOGO_RADIO_INDEX             },  // 10
                { L"radio kolor",             IDR_LOGO_RADIO_KOLOR_FM          },  // 10
                { L"radio naklo",             IDR_LOGO_RADIO_NAKLO             },  // 10
                { L"radio racja",             IDR_LOGO_RADIO_RACJA_            },  // 10
                { L"radio tczew",             IDR_LOGO_RADIO_TCZEW             },  // 10
                { L"radio warta",             IDR_LOGO_RADIO_WARTA             },  // 10
                { L"rmf classic",             IDR_LOGO_RMF_CLASSIC             },  // 10
                { L"twoje radio",             IDR_LOGO_TWOJE_RADIO             },  // 10
                { L"wasze radio",             IDR_LOGO_WASZE_RADIO_FM          },  // 10
                { L"radiofonia",              IDR_LOGO_RADIOFONIA_             },  // 10
                { L"orthodoxia",              IDR_LOGO_RADIO_ORTHODOXIA        },  // 10
                { L"radio eska",              IDR_LOGO_RADIO_ESKA              },  // 9 eska
                { L"radio alex",              IDR_LOGO_RADIO_ALEX              },  // 9
                { L"radio doxa",              IDR_LOGO_RADIO_DOXA              },  // 9
                { L"radio elka",              IDR_LOGO_RADIO_ELKA              },  // 9
                { L"radio fama",              IDR_LOGO_RADIO_FAMA              },  // 9
                { L"radio fara",              IDR_LOGO_RADIO_FARA              },  // 9
                { L"radio fest",              IDR_LOGO_RADIO_FEST              },  // 9
                { L"radio fiat",              IDR_LOGO_RADIO_FIAT              },  // 9
                { L"radio glos",              IDR_LOGO_RADIO_GLOS              },  // 9
                { L"radio jard",              IDR_LOGO_RADIO_JARD              },  // 9
                { L"jasna gora",              IDR_LOGO_RADIO_JASNA_GORA        },  // 9
                { L"radio jura",              IDR_LOGO_RADIO_JURA              },  // 9
                { L"radio mega",              IDR_LOGO_RADIO_MEGA              },  // 9
                { L"nowy swiat",              IDR_LOGO_RADIO_NOWY_SWIAT        },  // 9
                { L"radio nuta",              IDR_LOGO_RADIO_NUTA              },  // 9
                { L"radio nysa",              IDR_LOGO_RADIO_NYSA_FM           },  // 9
                { L"radio park",              IDR_LOGO_RADIO_PARK_FM           },  // 9
                { L"radio plus",              IDR_LOGO_RADIO_PLUS              },  // 9
                { L"traffic fm",              IDR_LOGO_RADIO_TRAFFIC_FM        },  // 9
                { L"radio wawa",              IDR_LOGO_RADIO_WAWA              },  // 9
                { L"radio wnet",              IDR_LOGO_RADIO_WNET              },  // 9
                { L"radio znin",              IDR_LOGO_RADIO_ZNIN_FM           },  // 9
                { L"weekend fm",              IDR_LOGO_WEEKEND_FM              },  // 9
                { L"antyradio",               IDR_LOGO_ANTYRADIO               },  // 9
                { L"chillizet",               IDR_LOGO_CHILLIZET_              },  // 9
                { L"meloradio",               IDR_LOGO_MELORADIO_FM            },  // 9
                { L"italo4you",               IDR_LOGO_RADIO_ITALO4YOU         },  // 9
                { L"zetchilli",               IDR_LOGO_ZET_CHILLI              },  // 9
                { L"eska rock",               IDR_LOGO_ESKAROCK                },  // 8
                { L"pop radio",               IDR_LOGO_POP_RADIO               },  // 8
                { L"radio 357",               IDR_LOGO_RADIO_357               },  // 8
                { L"ain karim",               IDR_LOGO_RADIO_AIN_KARIM         },  // 8
                { L"radio ccm",               IDR_LOGO_RADIO_CCM               },  // 8
                { L"radio gra",               IDR_LOGO_RADIO_GRA               },  // 8
                { L"radio hit",               IDR_LOGO_RADIO_HIT               },  // 8
                { L"radio oko",               IDR_LOGO_RADIO_OKO               },  // 8
                { L"radio ony",               IDR_LOGO_RADIO_ONY               },  // 8
                { L"radio ram",               IDR_LOGO_RADIO_RAM               },  // 8
                { L"radio rdn",               IDR_LOGO_RADIO_RDN               },  // 8
                { L"radio rsc",               IDR_LOGO_RADIO_RSC               },  // 8
                { L"radio sud",               IDR_LOGO_RADIO_SUD               },  // 8
                { L"radio tok",               IDR_LOGO_RADIO_TOK_FM            },  // 8
                { L"radio via",               IDR_LOGO_RADIO_VIA               },  // 8
                { L"radio zak",               IDR_LOGO_RADIO_ZAK               },  // 8
                { L"radio zet",               IDR_LOGO_RADIO_ZET               },  // 8
                { L"rmf maxxx",               IDR_LOGO_RMF_MAXXX               },  // 8
                { L"mc radio",                IDR_LOGO_MC_RADIO                },  // 7
                { L"norda fm",                IDR_LOGO_NORDA_FM                },  // 7
                { L"radio 90",                IDR_LOGO_RADIO_90                },  // 7
                { L"bayer fm",                IDR_LOGO_RADIO_BAYER_FM          },  // 7
                { L"radio em",                IDR_LOGO_RADIO_EM                },  // 7
                { L"radio zw",                IDR_LOGO_RADIO_ZW                },  // 7
                { L"rmf maxx",                IDR_LOGO_RMF_MAXXX               },  // 7
                { L"super fm",                IDR_LOGO_SUPER_FM                },  // 7
                { L"muzo fm",                 IDR_LOGO_MUZO_FM                 },  // 6
                { L"open fm",                 IDR_LOGO_OPEN_FM                 },  // 6
                { L"radio 5",                 IDR_LOGO_RADIO_5                 },  // 6
                { L"radio 7",                 IDR_LOGO_RADIO_7                 },  // 6
                { L"bon ton",                 IDR_LOGO_RADIO_BON_TON           },  // 6
                { L"radio q",                 IDR_LOGO_RADIO_Q_1007            },  // 6
                { L"eska 2",                  IDR_LOGO_ESKA2                   },  // 5
                { L"lem fm",                  IDR_LOGO_LEM_FM                  },  // 5
                { L"tok fm",                  IDR_LOGO_RADIO_TOK_FM            },  // 5
                { L"vox fm",                  IDR_LOGO_RADIO_VOX_FM            },  // 5
                { L"rmf fm",                  IDR_LOGO_RMF_FM                  },  // 5
                { L"uwm fm",                  IDR_LOGO_UWM_FM                  },  // 5
                { L"eska2",                   IDR_LOGO_ESKA2                   },  // 5
                { L"wnet",                    IDR_LOGO_RADIO_WNET              },  // 4
                { L"rdc",                     IDR_LOGO_RADIO_DLA_CIEBIE_RDC    },  // 3
                { L"rmf",                     IDR_LOGO_RMF                     },  // 3
                { L"radio warszawa",          IDR_LOGO_RADIO_WARSZAWA          },  // 13
                { L"radio wroclaw",           IDR_LOGO_RADIO_WROCLAW           },  // 12
                { L"radio poznan",            IDR_LOGO_RADIO_POZNAN            },  // 11
                { L"radio opole",             IDR_LOGO_RADIO_OPOLE             },  // 10
                { L"radio kielce",            IDR_LOGO_RADIO_KIELCE            },  // 11
                { L"radio krakow",            IDR_LOGO_RADIO_KRAKOW            },  // 11
                { L"radio gdansk",            IDR_LOGO_RADIO_GDANSK            },  // 11
                { L"radio gorzow",            IDR_LOGO_RADIO_GORZOW            },  // 11
                { L"radio szczecin",          IDR_LOGO_RADIO_SZCZECIN          },  // 13
                { L"radio rzeszow",           IDR_LOGO_RADIO_RZESZOW           },  // 12
                { L"radio malbork",           IDR_LOGO_RADIO_MALBORK           },  // 12
                { L"radio olsztyn",           IDR_LOGO_RADIO_OLSZTYN           },  // 12
                { L"radio bielsko",           IDR_LOGO_RADIO_BIELSKO           },  // 12
                { L"radio katowice",          IDR_LOGO_RADIO_KATOWICE          },  // 13
                { L"radio lodz",              IDR_LOGO_RADIO_LODZ              },  // 9
                { L"radio koszalin",          IDR_LOGO_RADIO_KOSZALIN          },  // 13
                { L"radio bialystok",         IDR_LOGO_RADIO_BIALYSTOK         },  // 14
                { L"radio kolobrzeg",         IDR_LOGO_RADIO_KOLOBRZEG         },  // 14
                { L"radio poland",            IDR_LOGO_RADIO_POLAND            },  // 11
                { L"radio pulawy",            IDR_LOGO_RADIO_PULAWY_24         },  // 11
                { L"radio mazowsze",          IDR_LOGO_RADIO_MAZOWSZE          },  // 13
            };

            // małe litery
            std::wstring stationNameLower;
            {
                std::lock_guard lk(g_state.mtx);
                if (stationIdx >= 0 && stationIdx < (int)g_state.stations.size())
                    stationNameLower = g_state.stations[stationIdx].name;
            }
            std::transform(stationNameLower.begin(), stationNameLower.end(),
                           stationNameLower.begin(), ::towlower);

            // małe litery + bez polskich znaków
            auto StripPolish = [](std::wstring s) -> std::wstring {
                static const std::pair<wchar_t,wchar_t> map[] = {
                    {L'\u0105',L'a'},{L'\u0107',L'c'},{L'\u0119',L'e'},{L'\u0142',L'l'},
                    {L'\u0144',L'n'},{L'\u00f3',L'o'},{L'\u015b',L's'},{L'\u017a',L'z'},
                    {L'\u017c',L'z'},{L'\u0104',L'a'},{L'\u0106',L'c'},{L'\u0118',L'e'},
                    {L'\u0141',L'l'},{L'\u0143',L'n'},{L'\u00d3',L'o'},{L'\u015a',L's'},
                    {L'\u0179',L'z'},{L'\u017b',L'z'},
                };
                for (auto& [from, to] : map)
                    for (auto& c : s) if (c == from) c = to;
                return s;
            };
            std::wstring stationNameStripped = StripPolish(stationNameLower);


            // małe litery + bez polskich znaków + tylko alfanum
            auto Normalize = [](const std::wstring& s) -> std::wstring {
                std::wstring r;
                for (wchar_t c : s)
                    if (iswalnum(c)) r += c;
                return r;
            };

            std::wstring stationNorm = Normalize(stationNameStripped);

            // małe litery + bez polskich znaków + tylko alfanum + bez "radio"
            std::wstring stationNoRadio = stationNorm;
            if (stationNoRadio.substr(0, 5) == L"radio")
                stationNoRadio = stationNoRadio.substr(5);

            // Max 3 wyrazy z oryginalnej nazwy (przed normalizacją)
            auto MaxThreeWords = [&](const std::wstring& src) -> std::wstring {
                std::wstring result;
                int words = 0;
                bool inWord = false;
                for (wchar_t c : src) {
                    if (c == L' ') {
                        if (inWord) { words++; if (words >= 3) break; }
                        inWord = false;
                    } else {
                        inWord = true;
                        result += c;
                    }
                }
                return result;
            };
            std::wstring stationmaxthreewords = Normalize(StripPolish(MaxThreeWords(stationNameLower)));

            // loop matches 
            auto NameMatches = [&](const wchar_t* fragment) -> bool {
                std::wstring logoNorm = Normalize(StripPolish(fragment));
                if (logoNorm.empty()) return false;

                std::wstring logoNoRadio = logoNorm;
                if (logoNoRadio.substr(0, 5) == L"radio")
                    logoNoRadio = logoNoRadio.substr(5);

                // 1-5: szukaj logoNorm w wariantach nazwy stacji
                if (stationNameLower.find(logoNorm)       != std::wstring::npos) return true;
                if (stationNameStripped.find(logoNorm)    != std::wstring::npos) return true;
                if (stationNorm.find(logoNorm)            != std::wstring::npos) return true;
                if (stationNoRadio.find(logoNorm)         != std::wstring::npos) return true;
                if (stationmaxthreewords.find(logoNorm)   != std::wstring::npos) return true;
                // 6-10: szukaj wariantów nazwy stacji w logoNorm (odwrócone)
                if (logoNorm.find(stationNameLower)       != std::wstring::npos) return true;
                if (logoNorm.find(stationNameStripped)    != std::wstring::npos) return true;
                if (logoNorm.find(stationNorm)            != std::wstring::npos) return true;
              // if (logoNorm.find(stationNoRadio)         != std::wstring::npos) return true;
              // if (logoNorm.find(stationmaxthreewords)   != std::wstring::npos) return true;
                  // 11: logoNoRadio zawiera pierwsze 3 wyrazy stacji
              // if (logoNoRadio.find(stationmaxthreewords) != std::wstring::npos) return true;
                if (stationmaxthreewords.find(logoNoRadio) != std::wstring::npos) return true;
                // 12: pierwsze 3 wyrazy stacji zawierają logoNoRadio
                if (!logoNoRadio.empty() && stationmaxthreewords.find(logoNoRadio) != std::wstring::npos) return true;
                return false;
            };

            // Jeśli lista stacji jeszcze pusta (start aplikacji),
            // użyj domyślnego logo — Eska Rock jest zawsze pierwsza
            const int nBundled = (int)(sizeof(BUNDLED_LOGOS) / sizeof(BUNDLED_LOGOS[0]));
            int matchId = -1;
            if (stationNameLower.empty()) {
                matchId = IDR_LOGO_ESKAROCK;
            } else {
                for (const auto& entry : BUNDLED_LOGOS) {
                    if (NameMatches(entry.nameFragment)) {
                        matchId = entry.resourceId;
                        break;
                    }
                }
            }

            if (matchId >= 0) {
                std::vector<BYTE> imgBytes = LoadLogoFromResource(matchId);
                if (!imgBytes.empty()) {
                    {
                        std::lock_guard lk(logoCacheMtx);
                        logoCache[stationIdx] = imgBytes;
                    }
                    uint32_t tok = ++logoToken;
                    auto* data = new std::vector<BYTE>(std::move(imgBytes));
                    if (!SafePostMessageTo(hwnd, WM_LOGO_READY,
                        (WPARAM)((uint64_t)tok | ((uint64_t)stationIdx << 32)),
                        (LPARAM)data)) {
                        delete data;
                    }
                    return;   // ← sieć nie jest odpytywana
                }
            }
        }

        uint32_t myToken = ++logoToken;

        // Brak bundlowanego logo — wyślij pusty sygnał żeby UI wiedział że szukanie skończone
        // (wyświetlone zostaną inicjały stacji jako fallback w Render)
        auto* emptyLogo = new std::vector<BYTE>();
        if (!SafePostMessageTo(hwnd, WM_LOGO_READY,
            (WPARAM)((uint64_t)myToken | ((uint64_t)stationIdx << 32)),
            (LPARAM)emptyLogo)) {
            delete emptyLogo;
        }   // pusty wektor = brak logo
    }

    // ── Klucz API Last.fm — zarejestruj darmowo na https://www.last.fm/api ──
    // Wpisz swój klucz poniżej (32 znaki hex):
    static constexpr const char* LASTFM_API_KEY = "ac57d693072e354e23764c188be3c4c3";

    // ════════════════════════════════════════════════════════════════════════
    //  FetchCoverAsync — pobiera okładkę z 4 źródeł w kolejności:
    //    1. iTunes Search API      (bez klucza, szybkie)
    //    2. Deezer API             (bez klucza, dobre dla EU)
    //    3. Last.fm API            (klucz API — ustaw LASTFM_API_KEY powyżej)
    //    4. MusicBrainz + CAA      (bez klucza, najszersza baza, wolniejsze)
    // ════════════════════════════════════════════════════════════════════════
    void FetchCoverAsync(HWND hwnd, std::wstring artist, std::wstring track)
    {
        uint32_t myToken = ++coverToken;

        std::thread([hwnd, artist, track, myToken, this]()
        {
            // ── Pomocnicza: pobierz bajty przez HTTPS GET ────────────────────
            // Opcjonalny dodatkowy nagłówek (np. User-Agent dla MusicBrainz)
            auto FetchHttps = [](const std::wstring& host,
                                 const std::wstring& path,
                                 const std::wstring& extraHeader = L"") -> std::vector<BYTE>
            {
                HINTERNET hS = WinHttpOpen(L"RadioTokarz/2026",
                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                if (!hS) return {};
                HINTERNET hC = WinHttpConnect(hS, host.c_str(),
                    INTERNET_DEFAULT_HTTPS_PORT, 0);
                if (!hC) { WinHttpCloseHandle(hS); return {}; }
                HINTERNET hR = WinHttpOpenRequest(hC, L"GET", path.c_str(),
                    nullptr, WINHTTP_NO_REFERER,
                    WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
                if (!hR) { WinHttpCloseHandle(hC); WinHttpCloseHandle(hS); return {}; }

                if (!extraHeader.empty())
                    WinHttpAddRequestHeaders(hR, extraHeader.c_str(), -1L,
                        WINHTTP_ADDREQ_FLAG_ADD);

                if (!WinHttpSendRequest(hR, WINHTTP_NO_ADDITIONAL_HEADERS,
                        0, nullptr, 0, 0, 0) ||
                    !WinHttpReceiveResponse(hR, nullptr))
                {
                    WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
                    return {};
                }
                std::vector<BYTE> data;
                DWORD av = 0;
                while (WinHttpQueryDataAvailable(hR, &av) && av > 0) {
                    size_t off = data.size();
                    data.resize(off + av);
                    DWORD rd = 0;
                    WinHttpReadData(hR, data.data() + off, av, &rd);
                    data.resize(off + rd);
                }
                WinHttpCloseHandle(hR); WinHttpCloseHandle(hC); WinHttpCloseHandle(hS);
                return data;
            };

            // ── Pomocnicza: pobierz tekst (JSON) ────────────────────────────
            auto FetchJson = [&](const std::wstring& host,
                                 const std::wstring& path,
                                 const std::wstring& extraHeader = L"") -> std::string
            {
                auto b = FetchHttps(host, path, extraHeader);
                return std::string(b.begin(), b.end());
            };

            // ── Pomocnicza: URL-encode query (RFC 3986, obsługa Unicode → UTF-8) ──
            auto UrlEncode = [](const std::wstring& s) -> std::wstring {
                // Konwertuj wstring → UTF-8
                int utf8Len = WideCharToMultiByte(CP_UTF8, 0,
                    s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
                std::string utf8(utf8Len, '\0');
                WideCharToMultiByte(CP_UTF8, 0,
                    s.c_str(), (int)s.size(), utf8.data(), utf8Len, nullptr, nullptr);

                // Percent-encode każdy bajt spoza bezpiecznego zakresu
                static const char hex[] = "0123456789ABCDEF";
                std::string enc;
                enc.reserve(utf8.size() * 3);
                for (unsigned char c : utf8) {
                    if (c == ' ')  { enc += '+'; }
                    else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                             (c >= '0' && c <= '9') ||
                             c == '-' || c == '_' || c == '.' || c == '~') {
                        enc += (char)c;
                    } else {
                        enc += '%';
                        enc += hex[c >> 4];
                        enc += hex[c & 0xF];
                    }
                }
                // Zwróć jako wstring (wynik jest czystym ASCII po enkodowaniu)
                return std::wstring(enc.begin(), enc.end());
            };

            // ── Pomocnicza: parsuj "https://host/path" → {host, path} ────────
            auto ParseUrl = [](const std::string& url,
                               std::string& outHost,
                               std::string& outPath) -> bool
            {
                auto after = url.find("://");
                if (after == std::string::npos) return false;
                after += 3;
                auto slash = url.find('/', after);
                if (slash == std::string::npos) return false;
                outHost = url.substr(after, slash - after);
                outPath = url.substr(slash);
                return !outHost.empty();
            };

            // ── Pomocnicza: pobierz obraz spod podanego URL (string) ─────────
            auto FetchImageUrl = [&](const std::string& url) -> std::vector<BYTE> {
                std::string host, path;
                if (!ParseUrl(url, host, path)) return {};
                return FetchHttps(Utf8ToWide(host), Utf8ToWide(path));
            };

            std::wstring encQuery   = UrlEncode(artist + L" " + track);
            std::wstring encArtist  = UrlEncode(artist);
            std::wstring encTrack   = UrlEncode(track);

            std::vector<BYTE>* imgData = nullptr;

            // ════════════════════════════════════════════════════════════════
            //  ŹRÓDŁO 1: iTunes Search API
            //  Endpoint: https://itunes.apple.com/search?term=...&entity=song&limit=1
            //  Klucz: nie wymagany
            // ════════════════════════════════════════════════════════════════
            if (!imgData && coverToken.load() == myToken)
            {
                std::wstring path = L"/search?term=" + encQuery +
                                    L"&entity=song&limit=1&media=music";
                std::string json = FetchJson(L"itunes.apple.com", path);

                auto pos = json.find("artworkUrl100");
                if (pos != std::string::npos) {
                    pos = json.find('"', pos + 14);
                    if (pos != std::string::npos) {
                        auto end2 = json.find('"', pos + 1);
                        if (end2 != std::string::npos) {
                            std::string url = json.substr(pos + 1, end2 - pos - 1);
                            // Podmień 100x100 → 600x600 dla wyższej jakości
                            auto r = url.rfind("100x100");
                            if (r != std::string::npos) url.replace(r, 7, "600x600");
                            auto bytes = FetchImageUrl(url);
                            if (!bytes.empty())
                                imgData = new std::vector<BYTE>(std::move(bytes));
                        }
                    }
                }
            }

            // ════════════════════════════════════════════════════════════════
            //  ŹRÓDŁO 2: Deezer API
            //  Endpoint: https://api.deezer.com/search?q=...&limit=1
            //  Klucz: nie wymagany
            //  Zwraca: album.cover_xl (1000x1000) lub album.cover_big (500x500)
            // ════════════════════════════════════════════════════════════════
            if (!imgData && coverToken.load() == myToken)
            {
                std::wstring path = L"/search?q=" + encQuery + L"&limit=1";
                std::string json = FetchJson(L"api.deezer.com", path);

                // Szukaj "cover_xl" (najwyższa jakość), potem "cover_big"
                std::string coverUrl;
                for (const auto& key : { "cover_xl", "cover_big", "cover_medium" }) {
                    auto pos = json.find(key);
                    if (pos == std::string::npos) continue;
                    pos = json.find('"', pos + strlen(key));
                    if (pos == std::string::npos) continue;
                    auto end2 = json.find('"', pos + 1);
                    if (end2 == std::string::npos) continue;
                    coverUrl = json.substr(pos + 1, end2 - pos - 1);
                    // Deezer może escapeować ukośniki jako \/
                    std::string fixed;
                    fixed.reserve(coverUrl.size());
                    for (size_t i = 0; i < coverUrl.size(); ++i) {
                        if (coverUrl[i] == '\\' && i + 1 < coverUrl.size()
                                && coverUrl[i+1] == '/') {
                            fixed += '/'; ++i;
                        } else {
                            fixed += coverUrl[i];
                        }
                    }
                    coverUrl = fixed;
                    break;
                }
                if (!coverUrl.empty()) {
                    auto bytes = FetchImageUrl(coverUrl);
                    if (!bytes.empty())
                        imgData = new std::vector<BYTE>(std::move(bytes));
                }
            }

            // ════════════════════════════════════════════════════════════════
            //  ŹRÓDŁO 3: Last.fm API
            //  Endpoint: https://ws.audioscrobbler.com/2.0/?method=track.getInfo&...
            //  Klucz: WYMAGANY — ustaw LASTFM_API_KEY na górze klasy
            //  Zwraca: obraz w rozmiarze "extralarge" (300x300) lub "mega"
            // ════════════════════════════════════════════════════════════════
            if (!imgData && coverToken.load() == myToken)
            {
                // Konwertuj klucz API na wstring
                std::string keyA(LASTFM_API_KEY);
                std::wstring wKey(keyA.begin(), keyA.end());

                std::wstring path =
                    L"/2.0/?method=track.getInfo"
                    L"&api_key=" + wKey +
                    L"&artist=" + encArtist +
                    L"&track="  + encTrack +
                    L"&format=json";

                std::string json = FetchJson(L"ws.audioscrobbler.com", path);

                // Last.fm zwraca tablicę "image": [{"#text":"url","size":"small"},...]
                // Szukamy "extralarge" lub "mega" (największe)
                std::string coverUrl;
                for (const auto& size : { "mega", "extralarge", "large" }) {
                    auto pos = json.find(size);
                    if (pos == std::string::npos) continue;
                    // Wróć przed "size" by znaleźć "#text" tego samego obiektu
                    // Struktura: {"#text":"URL","size":"extralarge"}
                    // Szukamy "#text" w oknie ~200 znaków przed "size"
                    size_t searchFrom = (pos > 200) ? pos - 200 : 0;
                    auto textPos = json.rfind("\"#text\"", pos);
                    if (textPos == std::string::npos || textPos < searchFrom) continue;
                    textPos = json.find('"', textPos + 7);
                    if (textPos == std::string::npos) continue;
                    auto textEnd = json.find('"', textPos + 1);
                    if (textEnd == std::string::npos) continue;
                    coverUrl = json.substr(textPos + 1, textEnd - textPos - 1);
                    if (!coverUrl.empty()) break;
                }
                if (!coverUrl.empty()) {
                    auto bytes = FetchImageUrl(coverUrl);
                    if (!bytes.empty())
                        imgData = new std::vector<BYTE>(std::move(bytes));
                }
            }

            // ════════════════════════════════════════════════════════════════
            //  ŹRÓDŁO 4: MusicBrainz + Cover Art Archive
            //  MusicBrainz: https://musicbrainz.org/ws/2/recording?query=...
            //  CAA:         https://coverartarchive.org/release/<mbid>/front
            //  Klucz: nie wymagany (rate limit: 1 req/s — akceptowalny jako fallback)
            // ════════════════════════════════════════════════════════════════
            if (!imgData && coverToken.load() == myToken)
            {
                // Krok 4a: znajdź MBID przez MusicBrainz Recordings API
                std::wstring mbPath =
                    L"/ws/2/recording?query=artist:" + encArtist +
                    L"+AND+recording:"               + encTrack  +
                    L"&limit=1&fmt=json";

                // MusicBrainz wymaga identyfikowalnego User-Agent
                std::string mbJson = FetchJson(
                    L"musicbrainz.org", mbPath,
                    L"User-Agent: RadioTokarz/2026 (radio@example.com)");

                // Wyciągnij pierwsze "id" z tablicy "releases"
                std::string mbid;
                {
                    auto rpos = mbJson.find("\"releases\"");
                    if (rpos != std::string::npos) {
                        auto idPos = mbJson.find("\"id\"", rpos);
                        if (idPos != std::string::npos) {
                            auto q1 = mbJson.find('"', idPos + 4);
                            auto q2 = mbJson.find('"', q1 + 1);
                            if (q1 != std::string::npos && q2 != std::string::npos)
                                mbid = mbJson.substr(q1 + 1, q2 - q1 - 1);
                        }
                    }
                }

                // Krok 4b: pobierz okładkę z Cover Art Archive
                // CAA zwraca 307 redirect → musimy sami obsłużyć Location:
                if (!mbid.empty() && coverToken.load() == myToken)
                {
                    std::wstring wMbid(mbid.begin(), mbid.end());
                    std::wstring caPath = L"/release/" + wMbid + L"/front";

                    HINTERNET hS = WinHttpOpen(L"RadioTokarz/2026",
                        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
                    if (hS) {
                        // Wyłącz auto-redirect — chcemy odczytać nagłówek Location
                        DWORD dwNoRedir = WINHTTP_DISABLE_REDIRECTS;
                        WinHttpSetOption(hS, WINHTTP_OPTION_DISABLE_FEATURE,
                            &dwNoRedir, sizeof(dwNoRedir));

                        HINTERNET hC = WinHttpConnect(hS,
                            L"coverartarchive.org", INTERNET_DEFAULT_HTTPS_PORT, 0);
                        if (hC) {
                            HINTERNET hR = WinHttpOpenRequest(hC, L"GET",
                                caPath.c_str(), nullptr, WINHTTP_NO_REFERER,
                                WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
                            if (hR) {
                                if (WinHttpSendRequest(hR,
                                        WINHTTP_NO_ADDITIONAL_HEADERS,
                                        0, nullptr, 0, 0, 0) &&
                                    WinHttpReceiveResponse(hR, nullptr))
                                {
                                    wchar_t locBuf[2048] = {};
                                    DWORD   locLen = sizeof(locBuf);
                                    WinHttpQueryHeaders(hR,
                                        WINHTTP_QUERY_LOCATION,
                                        WINHTTP_HEADER_NAME_BY_INDEX,
                                        locBuf, &locLen,
                                        WINHTTP_NO_HEADER_INDEX);

                                    std::wstring location(locBuf);
                                    if (!location.empty() && coverToken.load() == myToken)
                                    {
                                        // Parsuj host i ścieżkę z Location URL
                                        std::wstring imgHost, imgWPath;
                                        auto after = location.find(L"://");
                                        if (after != std::wstring::npos) {
                                            after += 3;
                                            auto slash = location.find(L'/', after);
                                            if (slash != std::wstring::npos) {
                                                imgHost  = location.substr(after, slash - after);
                                                imgWPath = location.substr(slash);
                                            }
                                        }
                                        if (!imgHost.empty()) {
                                            auto bytes = FetchHttps(imgHost, imgWPath);
                                            if (!bytes.empty())
                                                imgData = new std::vector<BYTE>(std::move(bytes));
                                        }
                                    }
                                }
                                WinHttpCloseHandle(hR);
                            }
                            WinHttpCloseHandle(hC);
                        }
                        WinHttpCloseHandle(hS);
                    }
                }
            }

            // ════════════════════════════════════════════════════════════════
            //  Wyślij wynik do wątku UI
            // ════════════════════════════════════════════════════════════════
            if (imgData) {
                if (coverToken.load() != myToken) { delete imgData; return; }
                if (!SafePostMessageTo(hwnd, WM_COVER_READY, (WPARAM)myToken, (LPARAM)imgData))
                    delete imgData;
            }

        }).detach();
    }

    void RebuildFilter() {
        dropFiltered.clear();
        std::lock_guard<std::mutex> lk(g_state.mtx);
        int n = (int)g_state.stations.size();
        std::wstring lo = dropFilter;
        for (auto& c : lo) c = (wchar_t)towlower(c);
        for (int i = 0; i < n; ++i) {
            std::wstring name = g_state.stations[i].name;
            for (auto& c : name) c = (wchar_t)towlower(c);
            if (lo.empty() || name.find(lo) != std::wstring::npos)
                dropFiltered.push_back(i);
        }
        dropScroll = 0;
        dropHover  = -1;
    }

    void CreateResources(HWND hwnd) {
        HRESULT hr;
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory);
        if (FAILED(hr)) {
            wchar_t buf[128];
            swprintf_s(buf, L"D2D1CreateFactory failed: 0x%08X", (unsigned)hr);
            MessageBoxW(hwnd, buf, L"Radio Tokarz - D2D error", MB_ICONERROR);
            return;
        }

        hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwFactory));
        if (FAILED(hr)) {
            wchar_t buf[128];
            swprintf_s(buf, L"DWriteCreateFactory failed: 0x%08X", (unsigned)hr);
            MessageBoxW(hwnd, buf, L"Radio Tokarz - DWrite error", MB_ICONERROR);
            return;
        }

        RECT rc; GetClientRect(hwnd, &rc);
        D2D1_SIZE_U sz = { (UINT32)rc.right, (UINT32)rc.bottom };
        hr = d2dFactory->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(),
            D2D1::HwndRenderTargetProperties(hwnd, sz),
            &rt);
        if (FAILED(hr)) {
            wchar_t buf[128];
            swprintf_s(buf, L"CreateHwndRenderTarget failed: 0x%08X", (unsigned)hr);
            MessageBoxW(hwnd, buf, L"Radio Tokarz - D2D RT error", MB_ICONERROR);
            return;
        }

        rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &brush);

        // WIC (dekodowanie okładek)
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&wicFactory));

        // Fonts
        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 20.f, L"pl-PL", &fntTitle);

        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 12.f, L"pl-PL", &fntMedium);

        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 11.f, L"pl-PL", &fntSmall);

        // ── Załaduj czcionkę DSEG7 bezpośrednio do DirectWrite z zasobu ────────
        // Używamy natywnego mechanizmu DWrite: CreateCustomFontCollection
        // — żadnych plików tymczasowych, zero GDI, działa ze wszystkimi wersjami DWrite
        {
            HRSRC   hRes  = FindResource(nullptr,
                                MAKEINTRESOURCE(IDR_FONT_DSEG7), L"BINARY");
            HGLOBAL hMem  = hRes  ? LoadResource(nullptr, hRes)  : nullptr;
            void*   pData = hMem  ? LockResource(hMem)           : nullptr;
            DWORD   size  = hRes  ? SizeofResource(nullptr, hRes) : 0;

            if (pData && size) {
                fontLoaderDSEG = new MemFontCollLoader(pData, (UINT64)size);
                HRESULT hrReg = dwFactory->RegisterFontCollectionLoader(fontLoaderDSEG);
                if (SUCCEEDED(hrReg)) {
                    // Klucz kolekcji = wskaźnik loadera (unikalny w obrębie procesu)
                    dwFactory->CreateCustomFontCollection(
                        fontLoaderDSEG,
                        &fontLoaderDSEG, sizeof(fontLoaderDSEG),
                        &fontCollDSEG);
                }
            }
        }
        // Użyj DSEG7 Classic dla zegara z własną kolekcją;
        // fallback na Consolas jeśli zasób nie załadowany
        dwFactory->CreateTextFormat(
            fontCollDSEG ? L"DSEG7 Classic" : L"Consolas",
            fontCollDSEG,   // <── tu przekazujemy kolekcję zamiast nullptr
            DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 54.f, L"pl-PL", &fntClock);

        // Czcionka daty — DSEG7, mniejsza niż zegar
        dwFactory->CreateTextFormat(
            fontCollDSEG ? L"DSEG7 Classic" : L"Consolas",
            fontCollDSEG,
            DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 22.f, L"pl-PL", &fntDate);

        // Fonty metadata (+50%)
        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 18.f, L"pl-PL", &fntMetaArtist);

        dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 17.f, L"pl-PL", &fntMetaTrack);

        // Wyłącz zawijanie i ustaw obcinanie z wielokropkiem dla linii metadanych
        {
            DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            IDWriteInlineObject* ellipsis = nullptr;
            dwFactory->CreateEllipsisTrimmingSign(fntMetaArtist, &ellipsis);
            fntMetaArtist->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fntMetaArtist->SetTrimming(&trim, ellipsis);
            if (ellipsis) ellipsis->Release();

            ellipsis = nullptr;
            dwFactory->CreateEllipsisTrimmingSign(fntMetaTrack, &ellipsis);
            fntMetaTrack->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fntMetaTrack->SetTrimming(&trim, ellipsis);
            if (ellipsis) ellipsis->Release();
        }
    }

    void DrawText(const std::wstring& s, IDWriteTextFormat* fmt,
        float x, float y, float w, float h, D2D1_COLOR_F col,
        DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING)
    {
        fmt->SetTextAlignment(align);
        brush->SetColor(col);
        rt->DrawText(s.c_str(), (UINT32)s.size(), fmt,
            D2D1::RectF(x, y, x + w, y + h), brush);
    }

    void FillRoundRect(float x, float y, float w, float h,
        float rx, D2D1_COLOR_F col)
    {
        brush->SetColor(col);
        rt->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), rx, rx), brush);
    }

    void StrokeRoundRect(float x, float y, float w, float h,
        float rx, D2D1_COLOR_F col, float stroke = 1.f)
    {
        brush->SetColor(col);
        rt->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), rx, rx),
            brush, stroke);
    }

    float MeasureTextWidth(const std::wstring& s, IDWriteTextFormat* fmt, float h)
    {
        if (!dwFactory || !fmt || s.empty()) return 0.f;
        IDWriteTextLayout* layout = nullptr;
        HRESULT hr = dwFactory->CreateTextLayout(
            s.c_str(), (UINT32)s.size(), fmt, 10000.f, h, &layout);
        if (FAILED(hr) || !layout) return 0.f;

        DWRITE_TEXT_METRICS metrics{};
        layout->GetMetrics(&metrics);
        layout->Release();
        return metrics.widthIncludingTrailingWhitespace;
    }

    void DrawScrollingText(ScrollTextState& state, const std::wstring& s,
        IDWriteTextFormat* fmt, float x, float y, float w, float h,
        D2D1_COLOR_F col)
    {
        if (s != state.text) {
            state.text = s;
            state.startMs = GetTickCount64();
        }

        float textW = MeasureTextWidth(s, fmt, h);
        if (textW <= w || textW <= 0.f) {
            DrawText(s, fmt, x, y, w, h, col);
            return;
        }

        static constexpr float SPEED_PX_PER_SEC = 30.f;
        static constexpr float PAUSE_SEC = 1.5f;
        float overflow = textW - w;
        float scrollSec = overflow / SPEED_PX_PER_SEC;
        float cycleSec = PAUSE_SEC + scrollSec + PAUSE_SEC;

        float elapsedSec = (GetTickCount64() - state.startMs) / 1000.f;
        float phase = std::fmod(elapsedSec, cycleSec);
        float offset = 0.f;
        if (phase > PAUSE_SEC) {
            float t = std::min(phase - PAUSE_SEC, scrollSec);
            offset = t * SPEED_PX_PER_SEC;
        }

        D2D1_RECT_F clip = D2D1::RectF(x, y, x + w, y + h);
        rt->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
        DrawText(s, fmt, x - offset, y, textW + 8.f, h, col);
        rt->PopAxisAlignedClip();
    }

    // ============================================================
    //  BUTTONS — dropdown, nav [▼][▲], START/STOP
    // ============================================================
    void RenderButtons(const Theme& t, float renderW) {
        // ── Stałe sekcji ─────────────────────────────────────
        float buttons_x = 10.f;                          // pad lewy
        float buttons_y = 6.f;                           // pad górny
        float buttons_w = renderW - buttons_x * 2;       // szerokość sekcji
        float buttons_h = 24.f;                          // wysokość wszystkich elementów

        float dropdown_x = buttons_x;                    // 10.f
        float dropdown_y = buttons_y;                    // 6.f
        float dropdown_w = 260.f;
        float dropdown_h = buttons_h;                    // 24.f

        float btn1_x = dropdown_x + dropdown_w + 6.f;   // 276.f  [▼] następna
        float btn1_y = buttons_y;                        // 6.f
        float btn1_w = buttons_h;                        // 24.f
        float btn1_h = buttons_h;                        // 24.f

        float btn2_x = btn1_x + btn1_w + 6.f;           // 306.f  [▲] poprzednia
        float btn2_y = buttons_y;                        // 6.f
        float btn2_w = buttons_h;                        // 24.f
        float btn2_h = buttons_h;                        // 24.f

        float startstop_w = 118.f;
        float startstop_h = buttons_h;                   // 24.f
        float startstop_x = buttons_x + buttons_w - startstop_w;  // 352.f
        float startstop_y = buttons_y;                   // 6.f

        // ── Dropdown (collapsed box) ──────────────────────────
        {
            std::lock_guard lk(g_state.mtx);
            int selIdx    = g_state.stationIdx.load();
            int nStations = (int)g_state.stations.size();

            dropRectL = dropdown_x; dropRectT = dropdown_y;
            dropRectR = dropdown_x + dropdown_w; dropRectB = dropdown_y + dropdown_h;

            D2D1_COLOR_F boxBg  = dropOpen ? t.accent :
                                  darkMode ? CLR_DROP_BG_DARK
                                           : CLR_DROP_BG_LIGHT;
            if (!dropOpen && dropBoxHover) {
                boxBg.r = std::min(1.f, boxBg.r + CLR_HOVER_BRIGHTEN);
                boxBg.g = std::min(1.f, boxBg.g + CLR_HOVER_BRIGHTEN);
                boxBg.b = std::min(1.f, boxBg.b + CLR_HOVER_BRIGHTEN);
            }
            D2D1_COLOR_F boxFg  = dropOpen ? CLR_TEXT_ON_ACCENT : t.accent;
            D2D1_COLOR_F boxBdr = dropOpen ? t.accent : t.border;

            FillRoundRect(dropdown_x, dropdown_y, dropdown_w, dropdown_h, 4.f, boxBg);
            StrokeRoundRect(dropdown_x, dropdown_y, dropdown_w, dropdown_h, 4.f,
                dropOpen ? t.accent : boxBdr, dropOpen ? 1.5f : 1.f);

            if (dropOpen) {
                if (dropFilter.empty()) {
                    D2D1_COLOR_F ph = darkMode ? CLR_PLACEHOLDER_DARK : CLR_PLACEHOLDER_LIGHT;
                    std::wstring ph_txt = std::wstring(dropCursorVisible ? L"|" : L" ") + L" Wpisz nazw\u0119";
                    DrawText(ph_txt, fntSmall, dropdown_x+8, dropdown_y+5, dropdown_w-28, dropdown_h-4, ph);
                } else {
                    std::wstring txt = dropFilter + (dropCursorVisible ? L"|" : L" ");
                    DrawText(txt, fntSmall, dropdown_x+8, dropdown_y+5, dropdown_w-28, dropdown_h-4, boxFg);
                }
            } else {
                std::wstring selName = stationsPopulated && nStations > 0
                    ? g_state.stations[std::clamp(selIdx, 0, nStations-1)].name
                    : L"\u0141adowanie stacji\u2026";
                if (selName.size() > 36) selName = selName.substr(0, 33) + L"\u2026";
                DrawText(selName, fntSmall, dropdown_x+8, dropdown_y+5, dropdown_w-28, dropdown_h-4, boxFg);
            }
            DrawText(dropOpen ? L"\u25b4" : L"\u25be", fntSmall,
                dropdown_x+dropdown_w-18, dropdown_y+5, 14, dropdown_h-4, boxFg,
                DWRITE_TEXT_ALIGNMENT_CENTER);
        }

        // ── NAV [▼] następna ─────────────────────────────────
        btnNextRect = { (LONG)btn1_x, (LONG)btn1_y, (LONG)(btn1_x+btn1_w), (LONG)(btn1_y+btn1_h) };
        D2D1_COLOR_F nextCol = darkMode ? CLR_NAV_BTN_DARK : CLR_NAV_BTN_LIGHT;
        if (btnNextHover) { nextCol.r = std::min(1.f,nextCol.r+CLR_HOVER_BRIGHTEN); nextCol.g = std::min(1.f,nextCol.g+CLR_HOVER_BRIGHTEN); nextCol.b = std::min(1.f,nextCol.b+CLR_HOVER_BRIGHTEN); }
        FillRoundRect(btn1_x, btn1_y, btn1_w, btn1_h, 4.f, nextCol);
        StrokeRoundRect(btn1_x, btn1_y, btn1_w, btn1_h, 4.f, t.border, 1.f);
        DrawText(L"\u25bc", fntSmall, btn1_x, btn1_y+5.f, btn1_w, btn1_h, t.accent,
            DWRITE_TEXT_ALIGNMENT_CENTER);

        // ── NAV [▲] poprzednia ───────────────────────────────
        btnPrevRect = { (LONG)btn2_x, (LONG)btn2_y, (LONG)(btn2_x+btn2_w), (LONG)(btn2_y+btn2_h) };
        D2D1_COLOR_F prevCol = darkMode ? CLR_NAV_BTN_DARK : CLR_NAV_BTN_LIGHT;
        if (btnPrevHover) { prevCol.r = std::min(1.f,prevCol.r+CLR_HOVER_BRIGHTEN); prevCol.g = std::min(1.f,prevCol.g+CLR_HOVER_BRIGHTEN); prevCol.b = std::min(1.f,prevCol.b+CLR_HOVER_BRIGHTEN); }
        FillRoundRect(btn2_x, btn2_y, btn2_w, btn2_h, 4.f, prevCol);
        StrokeRoundRect(btn2_x, btn2_y, btn2_w, btn2_h, 4.f, t.border, 1.f);
        DrawText(L"\u25b2", fntSmall, btn2_x, btn2_y+5.f, btn2_w, btn2_h, t.accent,
            DWRITE_TEXT_ALIGNMENT_CENTER);

        // ── START / STOP ──────────────────────────────────────
        btnRect = { (LONG)startstop_x, (LONG)startstop_y,
                    (LONG)(startstop_x+startstop_w), (LONG)(startstop_y+startstop_h) };
        bool playing = g_state.playing.load();
        D2D1_COLOR_F btnCol = t.btnBg;
        if (btnHover) {
            btnCol.r = std::min(1.f, btnCol.r + CLR_HOVER_BRIGHTEN);
            btnCol.g = std::min(1.f, btnCol.g + CLR_HOVER_BRIGHTEN);
            btnCol.b = std::min(1.f, btnCol.b + CLR_HOVER_BRIGHTEN);
        }
        FillRoundRect(startstop_x, startstop_y, startstop_w, startstop_h, 5.f, btnCol);
        StrokeRoundRect(startstop_x, startstop_y, startstop_w, startstop_h, 5.f, t.border, 1.f);
        DrawText(playing ? L"STOP" : L"START",
            fntMedium, startstop_x, startstop_y+5.f, startstop_w, startstop_h, t.accent,
            DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // ============================================================
    //  BUTTONS — rozwinięta lista dropdown (rysowana na wierzchu)
    // ============================================================
    void RenderDropdownList(const Theme& t) {
        if (!dropOpen) return;

        // ── Stałe sekcji — muszą zgadzać się z RenderButtons ─
        float dropdown_x = 10.f;    // buttons_x
        float dropdown_y = 6.f;     // buttons_y
        float dropdown_w = 260.f;
        float dropdown_h = 24.f;    // buttons_h

        static constexpr float dropdown_item_h = DROP_ITEM_H;
        static constexpr int   dropdown_visible = DROP_VISIBLE;

        std::lock_guard lk(g_state.mtx);
        int selIdx    = g_state.stationIdx.load();
        int nFiltered = (int)dropFiltered.size();
        if (nFiltered == 0 && dropFilter.empty()) return;

        float lx = dropdown_x;
        float ly = dropdown_y + dropdown_h + 2.f;
        int   vis = nFiltered > 0 ? std::min(dropdown_visible, nFiltered) : 1;
        float lw = dropdown_w;
        float lh = (float)vis * dropdown_item_h;
        dropListL = lx; dropListT = ly; dropListR = lx+lw; dropListB = ly+lh;

        D2D1_COLOR_F listBg    = darkMode ? CLR_LIST_BG_DARK   : CLR_LIST_BG_LIGHT;
        D2D1_COLOR_F shadowCol = darkMode ? CLR_SHADOW_DARK     : CLR_SHADOW_LIGHT;

        // Cień
        FillRoundRect(lx+3, ly+3, lw, lh, 4.f, shadowCol);
        // Solidne tło — przykrywa wszystko poniżej
        FillRoundRect(lx, ly, lw, lh, 4.f, listBg);
        StrokeRoundRect(lx, ly, lw, lh, 4.f, t.border, 1.f);

        D2D1_RECT_F clipR = {lx, ly, lx+lw, ly+lh};
        rt->PushAxisAlignedClip(clipR, D2D1_ANTIALIAS_MODE_ALIASED);

        if (nFiltered == 0) {
            D2D1_COLOR_F ph = darkMode ? CLR_PLACEHOLDER_DARK : CLR_PLACEHOLDER_LIGHT;
            DrawText(L"brak wynik\u00f3w", fntSmall, lx+8, ly+4, lw-16, dropdown_item_h-4, ph);
        } else {
            for (int i = 0; i < vis; ++i) {
                int fi = dropScroll + i;
                if (fi >= nFiltered) break;
                int idx = dropFiltered[fi];
                float iy = ly + (float)i * dropdown_item_h;
                bool isSelected = (idx == selIdx);
                bool isHovered  = (idx == dropHover);

                if (isSelected) {
                    FillRoundRect(lx+2, iy, lw-4, dropdown_item_h, 3.f, t.accent);
                } else if (isHovered) {
                    D2D1_COLOR_F hov = darkMode ? CLR_LIST_BG_DARK : CLR_LIST_BG_LIGHT;
                    hov.r = std::min(1.f, hov.r + CLR_HOVER_BRIGHTEN);
                    hov.g = std::min(1.f, hov.g + CLR_HOVER_BRIGHTEN);
                    hov.b = std::min(1.f, hov.b + CLR_HOVER_BRIGHTEN);
                    FillRoundRect(lx+2, iy, lw-4, dropdown_item_h, 3.f, hov);
                }

                std::wstring nm = g_state.stations[idx].name;
                if (nm.size() > 38) nm = nm.substr(0, 35) + L"\u2026";
                D2D1_COLOR_F fc = isSelected ? CLR_TEXT_ON_ACCENT : t.accent;
                DrawText(nm, fntSmall, lx+8, iy+4, lw-16, dropdown_item_h-4, fc);
            }
        }

        rt->PopAxisAlignedClip();

        // Scrollbar
        if (nFiltered > dropdown_visible) {
            float sbH = lh * (float)dropdown_visible / (float)nFiltered;
            float sbY = ly + lh * (float)dropScroll / (float)nFiltered;
            FillRoundRect(lx+lw-11, sbY, 9, sbH, 1.f, t.bg);
        }
    }

    void Render(HWND hwnd) {
        if (!rt) return;
        rt->BeginDraw();

        darkMode = IsDarkMode();
        Theme t = darkMode ? DarkTheme() : LightTheme();

        rt->Clear(t.bg);

        D2D1_SIZE_F rtSize = rt->GetSize();
        float renderW = rtSize.width;
        float renderH = rtSize.height;
        float pad = 10.f;

        // ── BUTTONS ──────────────────────────────────────────
        RenderButtons(t, renderW);

        // ── Status (obliczenia — rysowanie w RenderDisplay) ──
        PlayerStatus status = g_state.status.load();
        std::wstring statusStr = StatusText(status);
        if (status == PlayerStatus::Buffering) {
            ULONGLONG now     = GetTickCount64();
            ULONGLONG elapsed = (now - bufferStartMs) / 1000ULL;
            int remaining     = BUFFER_SEC - (int)elapsed;
            if (remaining < 0) remaining = 0;
            statusStr = std::format(L"buforowanie {}", remaining + 1);
        }
        D2D1_COLOR_F statusCol = t.accent;

        // ── Station name + metadata ──────────────────────────
        float y2 = 38.f;
        std::wstring stationName, metaArtist, metaTrack, codecName;
        int sampleRate=0, bitrate=0; bool stereo=true;
        {
            std::lock_guard lk(g_state.mtx);
            if (!g_state.stations.empty()) {
                int idx = std::clamp(g_state.stationIdx.load(), 0,
                    (int)g_state.stations.size()-1);
                stationName = g_state.stations[idx].name;
            }
            metaArtist = g_state.metaArtist;
            metaTrack  = g_state.metaTrack;
            codecName  = g_state.codecName;
            sampleRate = g_state.sampleRate;
            bitrate    = g_state.bitrate;
            stereo     = g_state.stereo;
        }

        // Szerokość lewej kolumny — zostawiamy miejsce na kwadrat okładki po prawej
        float leftW = renderW - pad*3 - COVER_SIZE;   // ~480 - 30 - 118 = 332 px

        // Linia 1: Autor (18px bold)
        std::wstring artistStr = metaArtist.empty() ? stationName : metaArtist;
        DrawScrollingText(artistScroll, artistStr, fntMetaArtist, pad, y2, leftW, 24, t.accent);

        // Linia 2: Tytuł utworu (17px)
        if (!metaTrack.empty()) {
            DrawScrollingText(trackScroll, metaTrack, fntMetaTrack, pad, y2+26, leftW, 22, t.accent);
        } else {
            trackScroll.text.clear();
            trackScroll.startMs = 0;
        }

        // Separator
        y2 += 52.f;
        brush->SetColor(t.accent);
        rt->DrawLine({pad, y2}, {pad + leftW, y2}, brush, 0.5f);
        y2 += 2.f;

        // Format info
        if (!codecName.empty()) {
            std::wstring ch    = stereo ? L"Stereo" : L"Mono";
            std::wstring srStr = (sampleRate > 0 ? std::to_wstring(sampleRate) : L"?") + L" Hz";
            std::wstring brStr = (bitrate    > 0 ? std::to_wstring(bitrate)    : L"?") + L" kbps";

            // Równe kolumny z separatorami
            float cw = leftW / 4.f;
            float x1 = pad;
            float x2 = pad + cw;
            float x3 = pad + cw * 2.f;
            float x4 = pad + cw * 3.f;

            DrawText(ch,        fntSmall, x1, y2, cw, 14, t.accent, DWRITE_TEXT_ALIGNMENT_CENTER);
            DrawText(L"|",      fntSmall, x2, y2, 4.f, 14, t.accent, DWRITE_TEXT_ALIGNMENT_LEADING);
            DrawText(srStr,     fntSmall, x2, y2, cw, 14, t.accent, DWRITE_TEXT_ALIGNMENT_CENTER);
            DrawText(L"|",      fntSmall, x3, y2, 4.f, 14, t.accent, DWRITE_TEXT_ALIGNMENT_LEADING);
            DrawText(brStr,     fntSmall, x3, y2, cw, 14, t.accent, DWRITE_TEXT_ALIGNMENT_CENTER);
            DrawText(L"|",      fntSmall, x4, y2, 4.f, 14, t.accent, DWRITE_TEXT_ALIGNMENT_LEADING);
            DrawText(codecName, fntSmall, x4, y2, cw, 14, t.accent, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            DrawText(L"\u2014", fntSmall, pad, y2, leftW, 14, t.accent, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        y2 += 18.f;

        // ── Cover art (prawy górny róg obszaru treści) ──────────
        {
            float cx = renderW - pad - COVER_SIZE;
            float cy = 41.f;
            D2D1_RECT_F coverRect = D2D1::RectF(cx, cy, cx + COVER_SIZE, cy + COVER_SIZE);

            if (coverBitmap) {
                // Okładka albumu — priorytet najwyższy
                rt->DrawBitmap(coverBitmap, coverRect,
                    1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            } else if (logoBitmap) {
                // Logo stacji — gdy brak okładki albumu
                // Tryb FIT: zachowaj proporcje, wycentruj w kwadracie COVER_SIZE x COVER_SIZE
                D2D1_SIZE_F bmpSize = logoBitmap->GetSize();
                float scaleX = COVER_SIZE / bmpSize.width;
                float scaleY = COVER_SIZE / bmpSize.height;
                float scale  = std::min(scaleX, scaleY);   // mniejsza skala = fit
                float fitW   = bmpSize.width  * scale;
                float fitH   = bmpSize.height * scale;
                float offX   = (COVER_SIZE - fitW) * 0.5f;
                float offY   = (COVER_SIZE - fitH) * 0.5f;
                D2D1_RECT_F fitRect = D2D1::RectF(
                    cx + offX, cy + offY,
                    cx + offX + fitW, cy + offY + fitH);
                rt->DrawBitmap(logoBitmap, fitRect,
                    1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            } else {
                // Placeholder — szary kwadrat z inicjałami nazwy stacji
                D2D1_COLOR_F coverBg = darkMode
                    ? CLR_COVER_BG_DARK
                    : CLR_COVER_BG_LIGHT;
                FillRoundRect(cx, cy, COVER_SIZE, COVER_SIZE, 4.f, coverBg);
                StrokeRoundRect(cx, cy, COVER_SIZE, COVER_SIZE, 4.f, t.border, 1.f);

                // Inicjały nazwy stacji (max 2 znaki)
                std::wstring initials;
                {
                    std::lock_guard lk(g_state.mtx);
                    int idx = g_state.stationIdx.load();
                    if (idx >= 0 && idx < (int)g_state.stations.size()) {
                        const auto& nm = g_state.stations[idx].name;
                        // Zbierz pierwsze litery każdego słowa (max 2)
                        bool nextWord = true;
                        for (wchar_t c : nm) {
                            if (c == L' ') { nextWord = true; continue; }
                            if (nextWord && initials.size() < 2) {
                                initials += towupper(c);
                                nextWord = false;
                            }
                        }
                    }
                }
                if (!initials.empty()) {
                    IDWriteTextFormat* fntInit = nullptr;
                    dwFactory->CreateTextFormat(L"Segoe UI", nullptr,
                        DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                        DWRITE_FONT_STRETCH_NORMAL, 36.f, L"pl-PL", &fntInit);
                    if (fntInit) {
                        DrawText(initials, fntInit,
                            cx, cy + COVER_SIZE/2.f - 24.f,
                            COVER_SIZE, 48.f, t.accent,
                            DWRITE_TEXT_ALIGNMENT_CENTER);
                        fntInit->Release();
                    }
                }
            }
        }

        // ── VU Meters: 20-segmentowy meter jak w małych radiach internetowych ──
        float meterW = leftW * 0.95f;
        float meterH = 10.f;
        float gap    = 5.f;

        UINT64 nowRender = GetTickCount64();

        auto drawMeter = [&](float mx, float my, float mw, float mh,
            float val, const wchar_t* label, UINT64* segTimes)
        {
            DrawText(label, fntSmall, mx, my-1.f, 12.f, 13.f, t.accent);

            float lx = mx + 14.f;
            float lw = mw - 14.f;
            float segGap = 2.f;
            float segW = (lw - segGap * (VU_SEGMENTS - 1)) / VU_SEGMENTS;
            int active = std::clamp((int)std::ceil(std::clamp(val, 0.f, 1.f) * VU_SEGMENTS), 0, VU_SEGMENTS);

            // Aktualizuj timestampy aktywnych segmentów
            for (int i = 0; i < active; ++i)
                segTimes[i] = nowRender;

            for (int i = 0; i < VU_SEGMENTS; ++i) {
                float x = lx + i * (segW + segGap);
                D2D1_COLOR_F col;
                if (i < active) {
                    col = t.meterFg;
                } else {
                    UINT64 silentMs = nowRender - segTimes[i];
                    float alpha = (silentMs >= VU_DIM_AFTER_MS)
                        ? 0.0f
                        : 0.38f * (1.f - (float)silentMs / (float)VU_DIM_AFTER_MS);
                    col = {t.meterBg.r, t.meterBg.g, t.meterBg.b, alpha};
                }
                FillRoundRect(x, my, segW, mh, 1.5f, col);
            }
        };

        drawMeter(pad, y2,            meterW, meterH, g_state.vuL.load(), L"L", vuSegTimeL);
        drawMeter(pad, y2+gap+meterH, meterW, meterH, g_state.vuR.load(), L"R", vuSegTimeR);
        y2 += meterH*2 + gap + 10.f;

        // ── Dolna belka ───────────────────────────────────────
        float BAR2 = 61.f;
        float barY = renderH - BAR2;
        FillRoundRect(0, barY, renderW, BAR2, 0, t.panel);
        brush->SetColor(t.border);
        // linia nad belką usunięta

        // ── Volume slider — zakotwiczony nad dolną belką ─────
        float sly  = barY - 27.f;
        brush->SetColor(t.accent);
        rt->DrawLine({pad, sly}, {pad + leftW, sly}, brush, 0.5f);
        sly += 4.f;

        DrawText(L"G\u0142o\u015bno\u015b\u0107", fntSmall, pad, sly, 62.f, 14.f, t.accent);

        sliderX = pad + 66.f;
        sliderY = sly + 6.f;
        sliderW = (leftW - 66.f - 108.f) * 0.80f;   // lewa kolumna minus etykieta i procent, -20%
        sliderH = 4.f;
        float slX = sliderX;
        float slY = sliderY;
        float slW = sliderW;
        float slH = sliderH;

        FillRoundRect(slX, slY, slW, slH, 2.f, t.sliderTrack);
        float fillW = slW * sliderVal;
        if (fillW > 2.f)
            FillRoundRect(slX, slY, fillW, slH, 2.f, t.sliderThumb);
        float thumbX = slX + fillW;
        brush->SetColor(t.sliderThumb);
        rt->FillEllipse(D2D1::Ellipse({thumbX, slY+slH/2.f}, 6.f, 6.f), brush);
        StrokeRoundRect(thumbX-6.f, slY+slH/2.f-6.f, 12.f, 12.f, 6.f, t.bg, 2.f);

        int volPct = (int)(sliderVal*100.f+0.5f);
        DrawText(std::format(L"{}%", volPct), fntSmall,
            slX+slW+20.f, sly, 34.f, 14.f, t.accent);  // +20 = 6(thumb radius) + 4(gap) + 10(extra)

        // Status — na prawo od volPct, na wysokości slidera
        {
            float sx = slX + slW + 20.f + 34.f + 15.f;
            float sy = slY + slH * 0.5f;
            brush->SetColor(statusCol);
            rt->FillEllipse(D2D1::Ellipse({sx, sy}, 3.5f, 3.5f), brush);
            DrawText(statusStr, fntSmall, sx + 7.f, sly, 70.f, 14.f, statusCol,
                DWRITE_TEXT_ALIGNMENT_LEADING);
        }

        // Godzina — lewa strona, duża (fntClock bold)
        SYSTEMTIME st; GetLocalTime(&st);
        auto clock = std::format(L"{:02d}:{:02d}", st.wHour, st.wMinute);
        DrawText(clock, fntClock, pad, barY - 1.f, 250.f, 10.f, t.accent);

        // Data — prawa strona, czcionka DSEG7 (ta sama co zegar)
        auto radioLabel = std::format(L"{:02d} - {:02d} - {:04d}", st.wDay, st.wMonth, st.wYear);
        DrawText(radioLabel, fntDate,
            renderW - 220.f, barY + 32.f, 210.f, 26.f, t.accent,
            DWRITE_TEXT_ALIGNMENT_TRAILING);

        // ── Dropdown expanded list — na wierzchu ──────────────
        // ── DROPDOWN LIST (na wierzchu wszystkiego) ───────────
        RenderDropdownList(t);

        rt->EndDraw();
    }

    // Returns slider rect for hit testing
    RECT SliderRect() const {
        return { (int)sliderX, (int)sliderY,
                 (int)(sliderX + sliderW), (int)(sliderY + sliderH) };
    }
};

static AppWindow g_app;

// ============================================================
//  Populate stations (D2D dropdown — just set flag)
// ============================================================
static void PopulateCombo() {
    if (g_app.stationsPopulated) return;
    std::lock_guard lk(g_state.mtx);
    if (!g_state.stationsReady) return;
    g_app.stationsPopulated = true;
}

// ============================================================
//  ChangeStation — zmiana stacji o delta (-1 = poprzednia, +1 = następna)
// ============================================================
static void ChangeStation(HWND hwnd, int delta) {
    std::lock_guard lk(g_state.mtx);
    int n = (int)g_state.stations.size();
    if (n == 0) return;

    bool wasPlaying = g_state.playing.load();
    if (wasPlaying) g_state.playing = false;

    int idx = g_state.stationIdx.load();
    g_state.stationIdx = (idx + delta + n) % n;

    g_state.metaTitle.clear();  g_state.metaFull.clear();
    g_state.metaArtist.clear(); g_state.metaTrack.clear();
    g_state.codecName.clear();  g_state.sampleRate = 0; g_state.bitrate = 0;

    // Wyczyść logo — nowa stacja
    if (g_app.logoBitmap) { g_app.logoBitmap->Release(); g_app.logoBitmap = nullptr; }
    g_app.logoStationIdx = -1;

    if (wasPlaying) {
        g_state.playing = true;
        g_state.status  = PlayerStatus::Buffering;
        g_app.bufferStartMs = GetTickCount64();
    }

    SafePostMessageTo(hwnd, WM_STATUS_UPDATE, 0, 0);
    InvalidateRect(hwnd, nullptr, FALSE);
}

// ============================================================
//  Window Procedure
// ============================================================
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {

    case WM_CREATE: {
        g_hwnd = hwnd;

        // Dark mode opt-in (Win11)
        BOOL dark = IsDarkMode() ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

        g_app.CreateResources(hwnd);

        // Render timer (~60 FPS)
        SetTimer(hwnd, 1, 1000 / RENDER_FPS, nullptr);
        // Clock timer (1s)
        SetTimer(hwnd, 2, 1000, nullptr);
        // Cursor blink timer (500ms)
        SetTimer(hwnd, 3, 500, nullptr);

        // Start loader thread
        std::thread(StationLoaderThread, hwnd).detach();

        // Start playback thread (waits for playing==true)
        std::thread(PlaybackThread).detach();

        // Wczytaj logo domyślnej stacji natychmiast — bez czekania na listę z internetu
        g_app.FetchLogoAsync(hwnd, g_state.stationIdx.load());

        return 0;
    }

    case WM_STATIONS_LOADED:
        PopulateCombo();
        // Start online checker
        std::thread(OnlineCheckerThread, hwnd).detach();
        // Wczytaj logo dla domyślnej stacji (indeks 0) od razu po załadowaniu
        g_app.FetchLogoAsync(hwnd, g_state.stationIdx.load());
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_STATUS_UPDATE:
    case WM_META_UPDATE:
        {
            std::wstring artist, track;
            {
                std::lock_guard lk(g_state.mtx);
                artist = g_state.metaArtist;
                track  = g_state.metaTrack;
            }
            // Czyść starą okładkę natychmiast
            if (g_app.coverBitmap) {
                g_app.coverBitmap->Release();
                g_app.coverBitmap = nullptr;
            }
            // Inkrementuj token zawsze — anuluje stare wątki pobierania okładki
            ++g_app.coverToken;
            // Pobierz okładkę jeśli mamy artystę i tytuł
            if (!artist.empty() && !track.empty()) {
                g_app.FetchCoverAsync(hwnd, artist, track);
            }
            // Zawsze ładuj logo stacji w tle — będzie widoczne gdy brak okładki
            {
                int idx = g_state.stationIdx.load();
                if (idx != g_app.logoStationIdx) {
                    if (g_app.logoBitmap) {
                        g_app.logoBitmap->Release();
                        g_app.logoBitmap = nullptr;
                    }
                    g_app.FetchLogoAsync(hwnd, idx);
                }
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_COVER_READY:
        {
            auto* data    = reinterpret_cast<std::vector<BYTE>*>(lp);
            uint32_t tok  = (uint32_t)wp;
            // Odrzuć jeśli utwór się zmienił w międzyczasie lub odtwarzanie zatrzymane
            if (tok == g_app.coverToken.load() && g_state.playing.load()) {
                // Sprawdź czy minęły LOGO_MIN_MS od załadowania logo
                ULONGLONG now     = GetTickCount64();
                ULONGLONG elapsed = (g_app.logoShownAt > 0)
                    ? (now - g_app.logoShownAt) : AppWindow::LOGO_MIN_MS;

                if (elapsed < AppWindow::LOGO_MIN_MS) {
                    // Za wcześnie — odłóż okładkę o pozostały czas
                    ULONGLONG delay = AppWindow::LOGO_MIN_MS - elapsed;
                    struct DeferredCover { std::vector<BYTE>* data; uint32_t tok; HWND hwnd; };
                    auto* dc = new DeferredCover{ data, tok, hwnd };
                    std::thread([dc, delay]() {
                        // Czekaj porcjami, żeby móc wcześniej przerwać przy zamknięciu okna
                        ULONGLONG remaining = delay;
                        while (remaining > 0 && !g_state.stopRequested.load()) {
                            ULONGLONG slice = (remaining > 50) ? 50 : remaining;
                            std::this_thread::sleep_for(std::chrono::milliseconds(slice));
                            remaining -= slice;
                        }
                        if (g_state.stopRequested.load()) {
                            // Okno zostało zniszczone — zwolnij dane i wyjdź
                            delete dc->data;
                        } else {
                            if (!SafePostMessageTo(dc->hwnd, WM_COVER_READY,
                                (WPARAM)dc->tok, (LPARAM)dc->data)) {
                                delete dc->data;
                            }
                        }
                        delete dc;
                    }).detach();
                    return 0;  // data zostanie zwolnione przez wątek
                }

                if (g_app.coverBitmap) {
                    g_app.coverBitmap->Release();
                    g_app.coverBitmap = nullptr;
                }
                g_app.coverBitmap = g_app.DecodeCoverBitmap(*data);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            delete data;
        }
        return 0;

    case WM_LOGO_READY:
        {
            auto* data      = reinterpret_cast<std::vector<BYTE>*>(lp);
            uint32_t tok    = (uint32_t)(wp & 0xFFFFFFFF);
            int      sidx   = (int)((uint64_t)wp >> 32);
            if (tok == g_app.logoToken.load()) {
                if (g_app.logoBitmap) {
                    g_app.logoBitmap->Release();
                    g_app.logoBitmap = nullptr;
                }
                // Pusty wektor = brak bundlowanego logo → wyświetlone zostaną inicjały
                if (!data->empty()) {
                    g_app.logoBitmap = g_app.DecodeCoverBitmap(*data);
                }
                g_app.logoStationIdx = sidx;
                g_app.logoShownAt    = GetTickCount64();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            delete data;
        }
        return 0;

    case WM_TIMER:
        // Re-check dark mode + redraw
        if (wp == 1 || wp == 2) {
            BOOL dark = IsDarkMode() ? TRUE : FALSE;
            DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        // Cursor blink
        if (wp == 3) {
            g_app.dropCursorVisible = !g_app.dropCursorVisible;
            if (g_app.dropOpen)
                InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        g_app.Render(hwnd);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;   // D2D handles background

    case WM_SIZE: {
        if (g_app.rt) {
            UINT w = LOWORD(lp), h = HIWORD(lp);
            g_app.rt->Resize({ w, h });
        }
        return 0;
    }

    case WM_COMMAND:
        // (nie używamy już natywnego combo)
        return 0;

    case WM_MOUSEWHEEL: {
        // Scroll dropdown gdy otwarty
        if (g_app.dropOpen) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -1 : 1;
            int nFilt = (int)g_app.dropFiltered.size();
            int maxScroll = std::max(0, nFilt - AppWindow::DROP_VISIBLE);
            g_app.dropScroll = std::clamp(g_app.dropScroll + delta, 0, maxScroll);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        float mx = (float)GET_X_LPARAM(lp);
        float my = (float)GET_Y_LPARAM(lp);

        // ── Dropdown scrollbar hit (PRZED resztą logiki dropdownu) ──
        if (g_app.dropOpen) {
            int nFiltered = (int)g_app.dropFiltered.size();
            if (nFiltered > AppWindow::DROP_VISIBLE) {
                float lx = g_app.dropListL, ly = g_app.dropListT;
                float lw = g_app.dropListR - lx, lh = g_app.dropListB - ly;
                float sbH = lh * (float)AppWindow::DROP_VISIBLE / (float)nFiltered;
                float sbY = ly + lh * (float)g_app.dropScroll / (float)nFiltered;
                if (mx >= lx+lw-11 && mx <= lx+lw &&
                    my >= sbY && my <= sbY+sbH)
                {
                    g_app.dropSbDragging        = true;
                    g_app.dropSbDragOriginY      = my;
                    g_app.dropSbDragOriginScroll = g_app.dropScroll;
                    SetCapture(hwnd);
                    return 0;
                }
            }
        }

        // ── Dropdown kliknięcie ──────────────────────────────
        if (g_app.dropOpen &&
            mx >= g_app.dropListL && mx <= g_app.dropListR &&
            my >= g_app.dropListT && my <= g_app.dropListB)
        {
            int row = (int)((my - g_app.dropListT) / AppWindow::DROP_ITEM_H);
            int fi  = g_app.dropScroll + row;
            int nFilt = (int)g_app.dropFiltered.size();
            int sel = (fi >= 0 && fi < nFilt) ? g_app.dropFiltered[fi] : -1;
            std::lock_guard lk(g_state.mtx);
            int nSt = (int)g_state.stations.size();
            if (sel >= 0 && sel < nSt) {
                bool wasPlaying = g_state.playing.load();
                if (wasPlaying) g_state.playing = false;
                g_state.stationIdx = sel;
                g_state.metaTitle.clear();
                g_state.metaFull.clear();
                g_state.metaArtist.clear();
                g_state.metaTrack.clear();
                g_state.codecName.clear();
                g_state.sampleRate = 0;
                g_state.bitrate    = 0;
                if (g_app.logoBitmap) { g_app.logoBitmap->Release(); g_app.logoBitmap = nullptr; }
                g_app.logoStationIdx = -1;
                if (g_app.coverBitmap) { g_app.coverBitmap->Release(); g_app.coverBitmap = nullptr; }
                if (wasPlaying) {
                    g_state.playing = true;
                    g_state.status  = PlayerStatus::Buffering;
                    g_app.bufferStartMs = GetTickCount64();
                }
            }
            g_app.dropOpen  = false;
            g_app.dropHover = -1;
            g_app.dropFilter.clear();
            g_app.dropFiltered.clear();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        // Kliknięto w collapsed box — toggle
        if (mx >= g_app.dropRectL && mx <= g_app.dropRectR &&
            my >= g_app.dropRectT && my <= g_app.dropRectB)
        {
            g_app.dropOpen = !g_app.dropOpen;
            if (g_app.dropOpen) {
                g_app.dropFilter.clear();
                g_app.RebuildFilter(); // wypełnia dropFiltered wszystkimi stacjami
                int vis = AppWindow::DROP_VISIBLE;
                int nFilt = (int)g_app.dropFiltered.size();
                int sel = g_state.stationIdx.load();
                // znajdź pozycję wybranej stacji w dropFiltered
                auto it = std::find(g_app.dropFiltered.begin(), g_app.dropFiltered.end(), sel);
                int filtPos = (it != g_app.dropFiltered.end()) ? (int)(it - g_app.dropFiltered.begin()) : 0;
                g_app.dropScroll = std::clamp(filtPos - vis / 2, 0, std::max(0, nFilt - vis));
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        // Kliknięto poza — zamknij dropdown
        if (g_app.dropOpen) {
            g_app.dropOpen  = false;
            g_app.dropHover = -1;
            g_app.dropFilter.clear();
            g_app.dropFiltered.clear();
            InvalidateRect(hwnd, nullptr, FALSE);
        }

        // Button hit?
        if (mx >= g_app.btnRect.left && mx <= g_app.btnRect.right &&
            my >= g_app.btnRect.top  && my <= g_app.btnRect.bottom)
        {
            bool playing = g_state.playing.load();
            if (!playing) {
                // START — reset logo jak przy zmianie stacji,
                // żeby sekwencja logo (3s) → cover działała poprawnie
                ++g_app.coverToken;
                if (g_app.coverBitmap) {
                    g_app.coverBitmap->Release();
                    g_app.coverBitmap = nullptr;
                }
                if (g_app.logoBitmap) {
                    g_app.logoBitmap->Release();
                    g_app.logoBitmap = nullptr;
                }
                g_app.logoStationIdx = -1;
                g_app.logoShownAt    = 0;
                {
                    std::lock_guard lk(g_state.mtx);
                    g_state.metaTitle.clear();
                    g_state.metaFull.clear();
                    g_state.metaArtist.clear();
                    g_state.metaTrack.clear();
                    g_state.codecName.clear();
                    g_state.sampleRate = 0;
                    g_state.bitrate    = 0;
                }
                g_state.playing = true;
                g_state.status  = PlayerStatus::Buffering;
                g_app.bufferStartMs = GetTickCount64();
            } else {
                // STOP
                g_state.playing = false;
                g_state.status  = PlayerStatus::Stop;
                // Unieważnij pending cover — żaden wątek FetchCoverAsync
                // nie nadpisze logo po zatrzymaniu
                ++g_app.coverToken;
                // Usuń okładkę i wróć do logo stacji
                if (g_app.coverBitmap) {
                    g_app.coverBitmap->Release();
                    g_app.coverBitmap = nullptr;
                }
                // Wyczyść metadane utworu
                {
                    std::lock_guard lk(g_state.mtx);
                    g_state.metaTitle.clear();
                    g_state.metaArtist.clear();
                    g_state.metaTrack.clear();
                }
            }
            PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
            InvalidateRect(hwnd, nullptr, FALSE);
        }

        // Prev button hit? (▲ = poprzednia stacja)
        if (mx >= g_app.btnPrevRect.left && mx <= g_app.btnPrevRect.right &&
            my >= g_app.btnPrevRect.top  && my <= g_app.btnPrevRect.bottom)
        {
            std::lock_guard lk(g_state.mtx);
            int n = (int)g_state.stations.size();
            if (n > 0) {
                bool wasPlaying = g_state.playing.load();
                if (wasPlaying) g_state.playing = false;
                int idx = g_state.stationIdx.load();
                g_state.stationIdx = (idx - 1 + n) % n;
                g_state.metaTitle.clear(); g_state.metaFull.clear();
                g_state.metaArtist.clear(); g_state.metaTrack.clear();
                g_state.codecName.clear(); g_state.sampleRate = 0; g_state.bitrate = 0;
                if (g_app.logoBitmap) { g_app.logoBitmap->Release(); g_app.logoBitmap = nullptr; }
                g_app.logoStationIdx = -1;
                if (wasPlaying) {
                    g_state.playing = true;
                    g_state.status  = PlayerStatus::Buffering;
                    g_app.bufferStartMs = GetTickCount64();
                }
            }
            PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
            InvalidateRect(hwnd, nullptr, FALSE);
        }

        // Next button hit? (▼ = następna stacja)
        if (mx >= g_app.btnNextRect.left && mx <= g_app.btnNextRect.right &&
            my >= g_app.btnNextRect.top  && my <= g_app.btnNextRect.bottom)
        {
            std::lock_guard lk(g_state.mtx);
            int n = (int)g_state.stations.size();
            if (n > 0) {
                bool wasPlaying = g_state.playing.load();
                if (wasPlaying) g_state.playing = false;
                int idx = g_state.stationIdx.load();
                g_state.stationIdx = (idx + 1) % n;
                g_state.metaTitle.clear(); g_state.metaFull.clear();
                g_state.metaArtist.clear(); g_state.metaTrack.clear();
                g_state.codecName.clear(); g_state.sampleRate = 0; g_state.bitrate = 0;
                if (g_app.logoBitmap) { g_app.logoBitmap->Release(); g_app.logoBitmap = nullptr; }
                g_app.logoStationIdx = -1;
                if (wasPlaying) {
                    g_state.playing = true;
                    g_state.status  = PlayerStatus::Buffering;
                    g_app.bufferStartMs = GetTickCount64();
                }
            }
            PostMessage(hwnd, WM_STATUS_UPDATE, 0, 0);
            InvalidateRect(hwnd, nullptr, FALSE);
        }

        // Slider hit?
        {
            RECT sr = g_app.SliderRect();
            float slX = (float)sr.left;
            float slW = (float)(sr.right - sr.left);
            if (mx >= slX - 10 && mx <= slX + slW + 10 &&
                my >= sr.top - 10 && my <= sr.bottom + 10)
            {
                g_app.sliderDragging = true;
                SetCapture(hwnd);
                float val = (mx - slX) / slW;
                val = std::clamp(val, 0.f, 1.f);
                g_app.sliderVal = val;
                g_state.volume  = val;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        float mx = (float)GET_X_LPARAM(lp);
        float my = (float)GET_Y_LPARAM(lp);

        // Dropdown hover
        if (g_app.dropOpen) {
            if (mx >= g_app.dropListL && mx <= g_app.dropListR &&
                my >= g_app.dropListT && my <= g_app.dropListB) {
                int row = (int)((my - g_app.dropListT) / AppWindow::DROP_ITEM_H);
                g_app.dropHover = g_app.dropScroll + row;
            } else {
                g_app.dropHover = -1;
            }
        }

        // Dropdown box hover (zamknięty)
        bool wasDropBoxHover = g_app.dropBoxHover;
        g_app.dropBoxHover = !g_app.dropOpen &&
            (mx >= g_app.dropRectL && mx <= g_app.dropRectR &&
             my >= g_app.dropRectT && my <= g_app.dropRectB);
        if (wasDropBoxHover != g_app.dropBoxHover)
            InvalidateRect(hwnd, nullptr, FALSE);

        // Button hover
        bool wasHover = g_app.btnHover;
        g_app.btnHover = (mx >= g_app.btnRect.left && mx <= g_app.btnRect.right &&
                          my >= g_app.btnRect.top  && my <= g_app.btnRect.bottom);
        bool wasPrevHover = g_app.btnPrevHover;
        bool wasNextHover = g_app.btnNextHover;
        g_app.btnPrevHover = (mx >= g_app.btnPrevRect.left && mx <= g_app.btnPrevRect.right &&
                              my >= g_app.btnPrevRect.top  && my <= g_app.btnPrevRect.bottom);
        g_app.btnNextHover = (mx >= g_app.btnNextRect.left && mx <= g_app.btnNextRect.right &&
                              my >= g_app.btnNextRect.top  && my <= g_app.btnNextRect.bottom);
        if (wasHover != g_app.btnHover || wasPrevHover != g_app.btnPrevHover || wasNextHover != g_app.btnNextHover)
            InvalidateRect(hwnd, nullptr, FALSE);

        // Dropdown scrollbar drag
        if (g_app.dropSbDragging) {
            int nFiltered = (int)g_app.dropFiltered.size();
            if (nFiltered > AppWindow::DROP_VISIBLE) {
                float lh = g_app.dropListB - g_app.dropListT;
                float pixelsPerItem = lh / (float)nFiltered;
                int delta = (int)((my - g_app.dropSbDragOriginY) / pixelsPerItem + 0.5f);
                int maxScroll = nFiltered - AppWindow::DROP_VISIBLE;
                g_app.dropScroll = std::clamp(g_app.dropSbDragOriginScroll + delta, 0, maxScroll);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }

        if (g_app.sliderDragging) {
            RECT sr = g_app.SliderRect();
            float slX = (float)sr.left;
            float slW = (float)(sr.right - sr.left);
            float val = (mx - slX) / slW;
            val = std::clamp(val, 0.f, 1.f);
            g_app.sliderVal = val;
            g_state.volume  = val;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (g_app.dropSbDragging) {
            g_app.dropSbDragging = false;
            ReleaseCapture();
        }
        if (g_app.sliderDragging) {
            g_app.sliderDragging = false;
            ReleaseCapture();
        }
        return 0;

    case WM_KEYDOWN: {
        // Klawiatura działa tylko gdy dropdown jest zamknięty
        // (gdy otwarty — WM_CHAR obsługuje wpisywanie filtra)
        if (!g_app.dropOpen) {
            switch (wp) {

            case VK_SPACE: {
                // Spacja = START / STOP
                bool playing = g_state.playing.load();
                if (!playing) {
                    // START — reset logo jak przy zmianie stacji,
                    // żeby sekwencja logo (3s) → cover działała poprawnie
                    ++g_app.coverToken;
                    if (g_app.coverBitmap) {
                        g_app.coverBitmap->Release();
                        g_app.coverBitmap = nullptr;
                    }
                    if (g_app.logoBitmap) {
                        g_app.logoBitmap->Release();
                        g_app.logoBitmap = nullptr;
                    }
                    g_app.logoStationIdx = -1;
                    g_app.logoShownAt    = 0;
                    {
                        std::lock_guard lk(g_state.mtx);
                        g_state.metaTitle.clear();
                        g_state.metaFull.clear();
                        g_state.metaArtist.clear();
                        g_state.metaTrack.clear();
                        g_state.codecName.clear();
                        g_state.sampleRate = 0;
                        g_state.bitrate    = 0;
                    }
                    g_state.playing = true;
                    g_state.status  = PlayerStatus::Buffering;
                    g_app.bufferStartMs = GetTickCount64();
                } else {
                    g_state.playing = false;
                    g_state.status  = PlayerStatus::Stop;
                    // Unieważnij pending cover — żaden wątek FetchCoverAsync
                    // nie nadpisze logo po zatrzymaniu
                    ++g_app.coverToken;
                    // Usuń okładkę i wróć do logo stacji
                    if (g_app.coverBitmap) {
                        g_app.coverBitmap->Release();
                        g_app.coverBitmap = nullptr;
                    }
                    // Wyczyść metadane utworu
                    {
                        std::lock_guard lk(g_state.mtx);
                        g_state.metaTitle.clear();
                        g_state.metaArtist.clear();
                        g_state.metaTrack.clear();
                    }
                }
                SafePostMessageTo(hwnd, WM_STATUS_UPDATE, 0, 0);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            case VK_UP: {
                // Strzałka góra = poprzednia stacja ▲
                ChangeStation(hwnd, -1);
                return 0;
            }

            case VK_DOWN: {
                // Strzałka dół = następna stacja ▼
                ChangeStation(hwnd, +1);
                return 0;
            }

            } // switch
        }
        return 0;
    }

    case WM_CHAR: {
        if (g_app.dropOpen) {
            if (wp == VK_BACK) {
                if (!g_app.dropFilter.empty())
                    g_app.dropFilter.pop_back();
            } else if (wp == VK_ESCAPE) {
                g_app.dropOpen = false;
                g_app.dropFilter.clear();
                g_app.dropFiltered.clear();
            } else if (wp >= 32) {
                g_app.dropFilter += (wchar_t)wp;
            }
            g_app.RebuildFilter();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED: {
        // Dark mode changed
        BOOL dark = IsDarkMode() ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        mm->ptMinTrackSize = { WIN_W, WIN_H };
        mm->ptMaxTrackSize = { WIN_W, WIN_H };
        return 0;
    }

    case WM_DESTROY:
        g_state.stopRequested = true;
        g_state.playing       = false;
        g_hwnd                = nullptr;
        ++g_app.coverToken;   // anuluj ewentualny oczekujący wątek
        if (g_app.coverBitmap) { g_app.coverBitmap->Release(); g_app.coverBitmap = nullptr; }
        if (g_app.wicFactory)  { g_app.wicFactory->Release();  g_app.wicFactory  = nullptr; }
        if (g_app.logoBitmap) {
            g_app.logoBitmap->Release();
            g_app.logoBitmap = nullptr;
        }
        if (g_app.fontCollDSEG) {
            g_app.fontCollDSEG->Release();
            g_app.fontCollDSEG = nullptr;
        }
        if (g_app.fontLoaderDSEG) {
            g_app.dwFactory->UnregisterFontCollectionLoader(g_app.fontLoaderDSEG);
            g_app.fontLoaderDSEG->Release();
            g_app.fontLoaderDSEG = nullptr;
        }
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProc(hwnd, msg, wp, lp);
}

// ============================================================
//  WinMain
// ============================================================
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    // Direct2D wymaga STA (apartment threaded)
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hrCom)) {
        wchar_t buf[128];
        swprintf_s(buf, L"CoInitializeEx failed: 0x%08X", (unsigned)hrCom);
        MessageBoxW(nullptr, buf, L"Radio Tokarz - blad startowy", MB_ICONERROR);
        return 1;
    }
    SetProcessDPIAware();

    // Load dark mode API
    HMODULE hUxTheme = LoadLibraryW(L"uxtheme.dll");
    if (hUxTheme)
        pfnShouldAppsUseDarkMode =
            reinterpret_cast<ShouldAppsUseDarkMode_t>(
                GetProcAddress(hUxTheme, MAKEINTRESOURCEA(132)));

    // FFmpeg init (implicit in newer versions, but explicit for older)
    // avformat_network_init(); // deprecated in ffmpeg 4.0+

    // Init volume
    g_app.sliderVal = 1.0f;
    g_state.volume  = 1.0f;

    // Register window class
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hIcon         = LoadIcon(hInst, MAKEINTRESOURCE(IDI_RADIO));
    wc.hIconSm       = LoadIcon(hInst, MAKEINTRESOURCE(IDI_RADIO));
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = WINDOW_CLASS;
    RegisterClassExW(&wc);

    // Compute centered window position
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);

    HWND hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        WINDOW_CLASS, WINDOW_TITLE,
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        (sw - WIN_W) / 2, (sh - WIN_H) / 2,
        WIN_W, WIN_H,
        nullptr, nullptr, hInst, nullptr);

    if (!hwnd) {
        wchar_t buf[128];
        swprintf_s(buf, L"CreateWindow failed: 0x%08X", GetLastError());
        MessageBoxW(nullptr, buf, L"Radio Tokarz - blad startowy", MB_ICONERROR);
        CoUninitialize();
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    CoUninitialize();
    return (int)msg.wParam;
}
