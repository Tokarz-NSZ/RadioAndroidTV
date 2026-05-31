package pl.tokarz.radio

import android.app.Application
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

class RadioViewModel(application: Application) : AndroidViewModel(application) {
    private val repository = RadioRepository(application)
    private val logoMatcher = LogoMatcher(application)
    private val coverCache = mutableMapOf<String, String?>()
    private val prefs = application.getSharedPreferences("favorites", android.content.Context.MODE_PRIVATE)

    private var coverJob: Job? = null
    private var playbackJob: Job? = null
    private var checkJob: Job? = null

    private val player = RadioPlayer(
        context = application,
        onStreamTitle = ::handleStreamTitle,
        onStreamName = { streamName ->
            _uiState.update { it.copy(streamName = streamName) }
        },
        onBuffering = { buffering ->
            _uiState.update {
                if (it.status == "offline") it
                else it.copy(
                    isBuffering = buffering,
                    status = when {
                        buffering -> "buforowanie"
                        it.isPlaying -> "odtwarzanie"
                        else -> "online"
                    },
                )
            }
        },
        onError = { _ ->
            _uiState.update {
                it.copy(
                    isPlaying = false,
                    isBuffering = false,
                    status = "offline",
                )
            }
        },

        onStreamFormat = { bitrate, sampleRate ->
            _uiState.update {
                it.copy(streamBitrate = bitrate, streamSampleRate = sampleRate)
            }
        },
    )

    private val _uiState = MutableStateFlow(RadioUiState())
    val uiState: StateFlow<RadioUiState> = _uiState

    init {
        viewModelScope.launch {
            val stations = repository.loadStations()
            val favorites = loadFavoritesFromPrefs()
            _uiState.update {
                it.copy(
                    stations = stations,
                    filteredStations = stations,
                    currentIndex = 0,
                    status = "buforowanie",
                    favorites = favorites,
                )
            }
            refreshLogo()
            checkCurrentStation()
        }
    }

    fun selectFavorite(slot: Int) {
        val station = _uiState.value.favorites[slot] ?: return
        selectStation(station)
    }

    fun setFavorite(slot: Int) {
        val station = _uiState.value.currentStation ?: return
        android.util.Log.d("RadioTokarz", "setFavorite slot=$slot station=${station.name}")
        val updated = _uiState.value.favorites.toMutableMap().also { it[slot] = station }
        _uiState.update { it.copy(favorites = updated) }
        saveFavoritesToPrefs(updated)
    }

    private fun loadFavoritesFromPrefs(): Map<Int, Station> {
        val result = mutableMapOf<Int, Station>()
        for (slot in 0..9) {
            val name = prefs.getString("fav_${slot}_name", null) ?: continue
            val url = prefs.getString("fav_${slot}_url", null) ?: continue
            val codec = prefs.getString("fav_${slot}_codec", "") ?: ""
            val bitrate = prefs.getInt("fav_${slot}_bitrate", 0)
            android.util.Log.d("RadioTokarz", "loadFavorite slot=$slot name=$name")
            result[slot] = Station(name = name, url = url, codec = codec, bitrate = bitrate)
        }
        return result
    }

    private fun saveFavoritesToPrefs(favorites: Map<Int, Station>) {
        val editor = prefs.edit()
        for (slot in 0..9) {
            val station = favorites[slot]
            if (station != null) {
                editor.putString("fav_${slot}_name", station.name)
                editor.putString("fav_${slot}_url", station.url)
                editor.putString("fav_${slot}_codec", station.codec)
                editor.putInt("fav_${slot}_bitrate", station.bitrate)
            } else {
                editor.remove("fav_${slot}_name")
                editor.remove("fav_${slot}_url")
                editor.remove("fav_${slot}_codec")
                editor.remove("fav_${slot}_bitrate")
            }
        }
        editor.apply()
    }

    fun setShowStationList(show: Boolean) {
        _uiState.update { it.copy(showStationList = show) }
    }

    fun setQuery(value: String) {
        _uiState.update { state ->
            val filtered = state.stations.filter {
                it.name.contains(value, ignoreCase = true)
            }
            state.copy(query = value, filteredStations = filtered)
        }
    }

    fun selectStation(station: Station) {
        val index = _uiState.value.stations.indexOfFirst { it.url == station.url }
        if (index >= 0) {
            changeStationTo(index)
            _uiState.update { it.copy(showStationList = false) }
        }
    }

    fun previousStation() {
        val stations = _uiState.value.stations
        if (stations.isEmpty()) return
        val nextIndex = (_uiState.value.currentIndex - 1 + stations.size) % stations.size
        changeStationTo(nextIndex)
    }

    fun nextStation() {
        val stations = _uiState.value.stations
        if (stations.isEmpty()) return
        val nextIndex = (_uiState.value.currentIndex + 1) % stations.size
        changeStationTo(nextIndex)
    }

    fun togglePlayback() {
        val state = _uiState.value
        val station = state.currentStation ?: return
        if (state.isPlaying) {
            player.stop()
            coverJob?.cancel()
            _uiState.update {
                it.copy(
                    isPlaying = false,
                    isBuffering = false,
                    status = "online",
                    coverUrl = null,
                    nowPlaying = NowPlaying(),
                    streamBitrate = 0,
                    streamSampleRate = 0,
                )
            }
        } else {
            checkJob?.cancel()
            _uiState.update {
                it.copy(
                    isPlaying = true,
                    isBuffering = true,
                    status = "buforowanie",
                    coverUrl = null,
                )
            }
            startStation(station)
        }
    }

    private fun changeStationTo(index: Int) {
        val wasPlaying = _uiState.value.isPlaying
        coverJob?.cancel()
        checkJob?.cancel()
        _uiState.update {
            it.copy(
                currentIndex = index,
                nowPlaying = NowPlaying(),
                streamName = "",
                coverUrl = null,
                logoAssetPath = null,
                isBuffering = wasPlaying,
                status = "buforowanie",
                streamBitrate = 0,
                streamSampleRate = 0,
            )
        }
        viewModelScope.launch { refreshLogo() }
        if (wasPlaying) {
            _uiState.value.currentStation?.let(::startStation)
        } else {
            checkCurrentStation()
        }
    }

    private fun checkCurrentStation() {
        val station = _uiState.value.currentStation ?: return
        checkJob?.cancel()
        checkJob = viewModelScope.launch {
            val playableUrl = repository.resolvePlayableUrl(station.url)
            val isOnline = repository.checkStreamOnline(playableUrl)
            if (_uiState.value.currentStation?.url == station.url && !_uiState.value.isPlaying) {
                _uiState.update {
                    it.copy(status = if (isOnline) "online" else "offline")
                }
            }
        }
    }

    private fun startStation(station: Station) {
        playbackJob?.cancel()
        playbackJob = viewModelScope.launch {
            val playableUrl = repository.resolvePlayableUrl(station.url)
            if (_uiState.value.currentStation?.url == station.url && _uiState.value.isPlaying) {
                player.play(playableUrl)
            }
        }
    }

    private fun handleStreamTitle(value: String) {
        val nowPlaying = NowPlaying.fromStreamTitle(value)
        if (nowPlaying.raw.isBlank()) return

        _uiState.update {
            it.copy(
                nowPlaying = nowPlaying,
                coverUrl = null,
                status = if (it.isPlaying) "odtwarzanie" else it.status,
            )
        }
        fetchCoverAfterLogoDelay(nowPlaying)
    }

    private fun fetchCoverAfterLogoDelay(nowPlaying: NowPlaying) {
        coverJob?.cancel()
        if (nowPlaying.artist.isBlank() || nowPlaying.title.isBlank()) return

        coverJob = viewModelScope.launch {
            delay(LOGO_MIN_MS)
            val key = "${nowPlaying.artist.lowercase()}|${nowPlaying.title.lowercase()}"
            val coverUrl = coverCache.getOrPut(key) {
                repository.findCoverUrl(nowPlaying.artist, nowPlaying.title)
            }
            if (_uiState.value.nowPlaying.raw == nowPlaying.raw) {
                _uiState.update { it.copy(coverUrl = coverUrl) }
            }
        }
    }

    private suspend fun refreshLogo() {
        val station = _uiState.value.currentStation ?: return
        val logo = logoMatcher.findLogo(station.name)
        _uiState.update { it.copy(logoAssetPath = logo) }
    }

    override fun onCleared() {
        checkJob?.cancel()
        playbackJob?.cancel()
        player.release()
        super.onCleared()
    }

    private companion object {
        const val LOGO_MIN_MS = 3_000L
    }
}
