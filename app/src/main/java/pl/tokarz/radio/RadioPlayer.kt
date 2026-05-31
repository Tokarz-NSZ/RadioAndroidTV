package pl.tokarz.radio

import android.content.Context
import androidx.annotation.OptIn
import androidx.media3.common.AudioAttributes
import androidx.media3.common.C
import androidx.media3.common.MediaItem
import androidx.media3.common.MediaMetadata
import androidx.media3.common.Metadata
import androidx.media3.common.PlaybackException
import androidx.media3.common.Player
import androidx.media3.common.util.UnstableApi
import androidx.media3.datasource.DefaultHttpDataSource
import androidx.media3.exoplayer.ExoPlayer
import androidx.media3.exoplayer.source.DefaultMediaSourceFactory
import androidx.media3.extractor.metadata.icy.IcyInfo
import androidx.media3.common.Tracks

@OptIn(UnstableApi::class)
class RadioPlayer(
    context: Context,
    private val onStreamTitle: (String) -> Unit,
    private val onStreamName: (String) -> Unit,
    private val onBuffering: (Boolean) -> Unit,
    private val onError: (String) -> Unit,
    private val onStreamFormat: (bitrate: Int, sampleRate: Int) -> Unit,
) {
    private val httpFactory = DefaultHttpDataSource.Factory()
        .setUserAgent("RadioTokarzTV/1.0")
        .setAllowCrossProtocolRedirects(true)
        .setDefaultRequestProperties(mapOf("Icy-MetaData" to "1"))

    private val player = ExoPlayer.Builder(context)
        .setMediaSourceFactory(DefaultMediaSourceFactory(httpFactory))
        .build()
        .apply {
            setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(C.USAGE_MEDIA)
                    .setContentType(C.AUDIO_CONTENT_TYPE_MUSIC)
                    .build(),
                true,
            )
            addListener(object : Player.Listener {
                override fun onPlaybackStateChanged(playbackState: Int) {
                    onBuffering(playbackState == Player.STATE_BUFFERING)
                }

                override fun onPlayerError(error: PlaybackException) {
                    onError("${error.errorCodeName}: ${error.message ?: "Blad odtwarzania"}")
                }

                override fun onMediaMetadataChanged(mediaMetadata: MediaMetadata) {
                    mediaMetadata.title?.toString()?.takeIf { it.isNotBlank() }?.let(onStreamTitle)
                }

                override fun onMetadata(metadata: Metadata) {
                    for (i in 0 until metadata.length()) {
                        val entry = metadata[i]
                        if (entry is IcyInfo) {
                            entry.title?.takeIf { it.isNotBlank() }?.let(onStreamTitle)
                            entry.url?.takeIf { it.isNotBlank() }?.let(onStreamName)
                        }
                    }
                }

                override fun onTracksChanged(tracks: Tracks) {
                    tracks.groups
                        .firstOrNull { it.isSelected }
                        ?.getTrackFormat(0)
                        ?.let { format ->
                            val bitrate = format.bitrate.takeIf { it != -1 } ?: 0
                            val sampleRate = format.sampleRate.takeIf { it != -1 } ?: 0
                            if (bitrate > 0 || sampleRate > 0) {
                                onStreamFormat(bitrate / 1000, sampleRate)
                            }
                        }
                }

            })
        }

    fun play(url: String) {
        player.stop()
        player.clearMediaItems()
        player.volume = 1f
        player.setMediaItem(MediaItem.fromUri(url))
        player.prepare()
        player.playWhenReady = true
        player.play()
    }

    fun stop() {
        player.stop()
        onBuffering(false)
    }

    fun release() {
        player.release()
    }
}
