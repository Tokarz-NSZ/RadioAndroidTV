package pl.tokarz.radio

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.serialization.encodeToString
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.contentOrNull
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.File
import java.net.URLEncoder
import java.util.Locale
import java.util.concurrent.TimeUnit

class RadioRepository(
    private val context: Context,
    private val client: OkHttpClient = OkHttpClient.Builder()
        .connectTimeout(10, TimeUnit.SECONDS)
        .readTimeout(12, TimeUnit.SECONDS)
        .build(),
    private val checkClient: OkHttpClient = OkHttpClient.Builder()
        .connectTimeout(5, TimeUnit.SECONDS)
        .readTimeout(5, TimeUnit.SECONDS)
        .build(),
) {
    private val json = Json { ignoreUnknownKeys = true }
    private val cacheFile = File(context.filesDir, CACHE_FILE_NAME)

    suspend fun loadStations(): List<Station> = withContext(Dispatchers.IO) {
        runCatching {
            val request = Request.Builder()
                .url("https://de1.api.radio-browser.info/json/stations/bycountrycodeexact/PL?order=clickcount&reverse=true&limit=500&hidebroken=true")
                .header("Accept", "application/json")
                .header("User-Agent", USER_AGENT)
                .build()

            val body = client.newCall(request).execute().use { response ->
                if (!response.isSuccessful) error("Radio Browser HTTP ${response.code}")
                response.body?.string().orEmpty()
            }

            val stations = json.decodeFromString<List<RadioBrowserStation>>(body)
                .mapNotNull { remote ->
                    val name = remote.name.orEmpty()
                    val url = remote.urlResolved.orEmpty().ifBlank { remote.url.orEmpty() }
                    if (name.isBlank() || url.isBlank()) return@mapNotNull null
                    Station(
                        name = name,
                        url = url,
                        codec = remote.codec.orEmpty(),
                        bitrate = remote.bitrate ?: 0,
                        favicon = remote.favicon.orEmpty(),
                    )
                }
                .distinctBy { it.url }
                .moveEskaRockFirst()

            saveStationsCache(stations)
            stations
        }.getOrElse {
            loadStationsCache() ?: fallbackStations
        }
    }

    private fun saveStationsCache(stations: List<Station>) {
        runCatching {
            val serializable = stations.map {
                CachedStation(
                    name = it.name,
                    url = it.url,
                    codec = it.codec,
                    bitrate = it.bitrate,
                    favicon = it.favicon,
                )
            }
            cacheFile.writeText(json.encodeToString(serializable))
        }
    }

    private fun loadStationsCache(): List<Station>? = runCatching {
        if (!cacheFile.exists()) return@runCatching null
        val cached = json.decodeFromString<List<CachedStation>>(cacheFile.readText())
        if (cached.isEmpty()) return@runCatching null
        cached.map {
            Station(
                name = it.name,
                url = it.url,
                codec = it.codec,
                bitrate = it.bitrate,
                favicon = it.favicon,
            )
        }
    }.getOrNull()

    suspend fun checkStreamOnline(url: String): Boolean = withContext(Dispatchers.IO) {
        runCatching {
            val request = Request.Builder()
                .url(url)
                .get()
                .header("User-Agent", USER_AGENT)
                .build()
            checkClient.newCall(request).execute().use { response ->
                response.isSuccessful || response.code in 200..299
            }
        }.getOrElse { false }
    }

    suspend fun findCoverUrl(artist: String, title: String): String? = withContext(Dispatchers.IO) {
        if (artist.isBlank() || title.isBlank()) return@withContext null

        findItunesCoverUrl(artist, title)
            ?: findDeezerCoverUrl(artist, title)
            ?: findLastFmCoverUrl(artist, title)
            ?: findMusicBrainzCoverUrl(artist, title)
    }

    private fun findItunesCoverUrl(artist: String, title: String): String? = runCatching {
        val query = "${artist} ${title}".urlQuery()
        val body = getText("https://itunes.apple.com/search?term=$query&entity=song&limit=1&media=music")
        val root = json.parseToJsonElement(body).jsonObject
        val result = root["results"]?.jsonArray?.firstOrNull()?.jsonObject ?: return@runCatching null
        result["artworkUrl100"]?.jsonPrimitive?.contentOrNull
            ?.replace("100x100", "600x600")
    }.getOrNull()

    private fun findDeezerCoverUrl(artist: String, title: String): String? = runCatching {
        val query = "${artist} ${title}".urlQuery()
        val body = getText("https://api.deezer.com/search?q=$query&limit=1")
        val root = json.parseToJsonElement(body).jsonObject
        val album = root["data"]?.jsonArray?.firstOrNull()?.jsonObject?.get("album")?.jsonObject
            ?: return@runCatching null
        listOf("cover_xl", "cover_big", "cover_medium")
            .firstNotNullOfOrNull { key -> album[key]?.jsonPrimitive?.contentOrNull }
    }.getOrNull()

    private fun findLastFmCoverUrl(artist: String, title: String): String? = runCatching {
        val url = "https://ws.audioscrobbler.com/2.0/" +
            "?method=track.getInfo" +
            "&api_key=$LASTFM_API_KEY" +
            "&artist=${artist.urlQuery()}" +
            "&track=${title.urlQuery()}" +
            "&format=json"
        val body = getText(url)
        val root = json.parseToJsonElement(body).jsonObject
        val images = root["track"]?.jsonObject?.get("album")?.jsonObject?.get("image") as? JsonArray
            ?: root["track"]?.jsonObject?.get("image") as? JsonArray
            ?: return@runCatching null

        listOf("mega", "extralarge", "large").firstNotNullOfOrNull { size ->
            images.firstOrNull { image ->
                val obj = image as? JsonObject
                obj?.get("size")?.jsonPrimitive?.contentOrNull == size
            }?.jsonObject?.get("#text")?.jsonPrimitive?.contentOrNull?.takeIf { it.isNotBlank() }
        }
    }.getOrNull()

    private fun findMusicBrainzCoverUrl(artist: String, title: String): String? {
        runCatching {
            val query = "artist:${artist.urlQuery()} AND recording:${title.urlQuery()}"
            val request = Request.Builder()
                .url("https://musicbrainz.org/ws/2/recording?query=$query&limit=1&fmt=json")
                .header("Accept", "application/json")
                .header("User-Agent", USER_AGENT)
                .build()

            val musicBrainzJson = client.newCall(request).execute().use { response ->
                if (!response.isSuccessful) return@runCatching null
                response.body?.string().orEmpty()
            }

            val releaseId = Regex("\"releases\"\\s*:\\s*\\[.*?\"id\"\\s*:\\s*\"([^\"]+)\"", RegexOption.DOT_MATCHES_ALL)
                .find(musicBrainzJson)
                ?.groupValues
                ?.getOrNull(1)
                ?: return@runCatching null

            val coverRequest = Request.Builder()
                .url("https://coverartarchive.org/release/$releaseId/front")
                .header("User-Agent", USER_AGENT)
                .build()

            client.newCall(coverRequest).execute().use { response ->
                if (response.isSuccessful) response.request.url.toString() else null
            }
        }.getOrNull()?.let { return it }

        return null
    }

    private fun getText(url: String): String {
        val request = Request.Builder()
            .url(url)
            .header("Accept", "application/json")
            .header("User-Agent", USER_AGENT)
            .build()

        return client.newCall(request).execute().use { response ->
            if (!response.isSuccessful) error("HTTP ${response.code}")
            response.body?.string().orEmpty()
        }
    }

    suspend fun resolvePlayableUrl(url: String): String = withContext(Dispatchers.IO) {
        val lower = url.lowercase(Locale.US)
        if (!lower.endsWith(".pls") && !lower.endsWith(".m3u") && !lower.endsWith(".m3u8")) {
            return@withContext url
        }

        runCatching {
            val request = Request.Builder()
                .url(url)
                .header("User-Agent", USER_AGENT)
                .build()
            val body = client.newCall(request).execute().use { response ->
                if (!response.isSuccessful) return@runCatching url
                response.body?.string().orEmpty()
            }
            parsePlaylistUrl(body) ?: url
        }.getOrElse { url }
    }

    private fun parsePlaylistUrl(body: String): String? {
        body.lineSequence()
            .map { it.trim() }
            .firstOrNull { it.startsWith("File", ignoreCase = true) && it.contains("=") }
            ?.substringAfter("=")
            ?.trim()
            ?.takeIf { it.startsWith("http", ignoreCase = true) }
            ?.let { return it }

        return body.lineSequence()
            .map { it.trim() }
            .firstOrNull {
                it.startsWith("http", ignoreCase = true) &&
                    !it.startsWith("#") &&
                    !it.contains(".pls", ignoreCase = true)
            }
    }

    private fun String.urlQuery(): String =
        URLEncoder.encode(this, Charsets.UTF_8.name())

    private fun List<Station>.moveEskaRockFirst(): List<Station> {
        val idx = indexOfFirst { it.name.contains("eska rock", ignoreCase = true) }
        if (idx <= 0) return this
        return listOf(this[idx]) + filterIndexed { index, _ -> index != idx }
    }

    companion object {
        private const val USER_AGENT = "RadioTokarzTV/1.0 (Android TV)"
        private const val LASTFM_API_KEY = "ac57d693072e354e23764c188be3c4c3"
        private const val CACHE_FILE_NAME = "stations_cache.json"

        val fallbackStations = listOf(
            Station("Eska Rock", "https://www.eskarock.pl/data/sites/4/eska-rock.pls", "MP3", 128),
            Station("Eska", "https://listen.radioapi.eu/eska/mp3/icecast.audio", "MP3", 128),
            Station("RMF FM", "https://rs101-krk.rmfstream.pl/RMFFM48", "MP3", 128),
            Station("RMF MAXXX", "https://rs201-krk.rmfstream.pl/RMFMAXXX48", "MP3", 128),
            Station("Radio ZET", "https://n-22-19.dcs.redcdn.pl/sc/o2/Eurozet/live/audio.livx", "AAC", 128),
            Station("Antyradio", "https://an.cdn.eurozet.pl/ant-web.mp3", "MP3", 128),
            Station("Radio Nowy Swiat", "https://stream.rcs.revma.com/ypqpn0xkp3zuv", "AAC", 128),
            Station("Meloradio", "https://n-22-20.dcs.redcdn.pl/sc/o2/Eurozet/live/meloradio.livx", "AAC", 96),
            Station("Radio Zlote Przeboje", "https://n-22-17.dcs.redcdn.pl/sc/o2/Eurozet/live/zlote.livx", "AAC", 96),
            Station("Radio Kampus", "https://stream5.nadaje.com:9105/;", "MP3", 128),
        )
    }
}
