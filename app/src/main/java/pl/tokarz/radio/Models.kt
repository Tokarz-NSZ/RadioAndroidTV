package pl.tokarz.radio

import kotlinx.serialization.SerialName
import kotlinx.serialization.Serializable

data class Station(
    val name: String,
    val url: String,
    val codec: String = "",
    val bitrate: Int = 0,
    val favicon: String = "",
)

@Serializable
data class RadioBrowserStation(
    val name: String? = "",
    @SerialName("url_resolved") val urlResolved: String? = "",
    val url: String? = "",
    val codec: String? = "",
    val bitrate: Int? = 0,
    val favicon: String? = "",
)

// Model używany wyłącznie do zapisu/odczytu cache stacji na dysku
@Serializable
data class CachedStation(
    val name: String,
    val url: String,
    val codec: String = "",
    val bitrate: Int = 0,
    val favicon: String = "",
)

data class NowPlaying(
    val raw: String = "",
    val artist: String = "",
    val title: String = "",
) {
    companion object {
        fun fromStreamTitle(value: String?): NowPlaying {
            val cleaned = value
                ?.trim()
                ?.trim('\'', '"')
                ?.replace(Regex("\\s+"), " ")
                .orEmpty()

            if (cleaned.isBlank()) return NowPlaying()

            val separators = listOf(" - ", " \u2013 ", " \u2014 ", " / ")
            separators.forEach { separator ->
                val index = cleaned.indexOf(separator)
                if (index > 0) {
                    return NowPlaying(
                        raw = cleaned,
                        artist = cleaned.substring(0, index).trim(),
                        title = cleaned.substring(index + separator.length).trim(),
                    )
                }
            }

            val looseMatch = Regex("""^(.+?)\s+[-\u2013\u2014/]\s+(.+)$""").find(cleaned)
            if (looseMatch != null) {
                return NowPlaying(
                    raw = cleaned,
                    artist = looseMatch.groupValues[1].trim(),
                    title = looseMatch.groupValues[2].trim(),
                )
            }

            return NowPlaying(raw = cleaned, title = cleaned)
        }
    }
}

data class RadioUiState(
    val stations: List<Station> = emptyList(),
    val filteredStations: List<Station> = emptyList(),
    val currentIndex: Int = 0,
    val query: String = "",
    val isPlaying: Boolean = false,
    val isBuffering: Boolean = false,
    val status: String = "online",
    val nowPlaying: NowPlaying = NowPlaying(),
    val streamName: String = "",
    val logoAssetPath: String? = null,
    val coverUrl: String? = null,
    val streamBitrate: Int = 0,
    val streamSampleRate: Int = 0,
    val showStationList: Boolean = false,
    val favorites: Map<Int, Station> = emptyMap(),
) {
    val currentStation: Station?
        get() = stations.getOrNull(currentIndex)

    val displayArtist: String
        get() = nowPlaying.artist.ifBlank { currentStation?.name.orEmpty() }

    val displayTitle: String
        get() = nowPlaying.title.ifBlank { nowPlaying.raw }

    val artUri: String?
        get() = coverUrl ?: logoAssetPath?.let { "file:///android_asset/logos/$it" }
}
