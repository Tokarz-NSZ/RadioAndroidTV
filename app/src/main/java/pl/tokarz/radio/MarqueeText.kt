package pl.tokarz.radio

import androidx.compose.animation.core.LinearEasing
import androidx.compose.animation.core.animate
import androidx.compose.animation.core.tween
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.SubcomposeLayout
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.delay

/**
 * Wyświetla pojedynczą linię tekstu. Gdy tekst nie mieści się w dostępnej szerokości,
 * przewija go w pętli w lewo – kopia tekstu pojawia się zaraz za oryginałem,
 * więc przewijanie jest ciągłe bez pustych przerw. Pauza tylko przed startem.
 *
 * @param text          Tekst do wyświetlenia.
 * @param color         Kolor tekstu.
 * @param style         Styl tekstu (rozmiar, grubość itp.).
 * @param pauseMillis   Czas postoju przed pierwszym startem i po każdej pętli.
 * @param speedDpPerSec Prędkość przewijania w dp/s.
 * @param gap           Odstęp między końcem tekstu a początkiem jego kopii.
 * @param modifier      Modifier kontenera.
 */
@Composable
fun MarqueeText(
    text: String,
    color: Color,
    style: TextStyle,
    modifier: Modifier = Modifier,
    pauseMillis: Long = 2000L,
    speedDpPerSec: Float = 60f,
    gap: Dp = 80.dp,
) {
    val density = LocalDensity.current

    var containerWidthPx by remember { mutableIntStateOf(0) }
    var textWidthPx by remember { mutableIntStateOf(0) }
    var offsetPx by remember(text) { mutableFloatStateOf(0f) }

    val needsScroll = textWidthPx > containerWidthPx

    LaunchedEffect(text, textWidthPx, containerWidthPx) {
        if (!needsScroll) {
            offsetPx = 0f
            return@LaunchedEffect
        }

        val gapPx = with(density) { gap.toPx() }
        // Jedna pętla = przesunięcie o dokładnie (textWidth + gap).
        // W tym momencie kopia tekstu jest dokładnie tam gdzie był oryginał – reset niewidoczny.
        val loopDistancePx = textWidthPx + gapPx
        val speedPxPerMs = with(density) { speedDpPerSec.dp.toPx() } / 1000f
        val durationMs = (loopDistancePx / speedPxPerMs).toInt().coerceAtLeast(500)

        delay(pauseMillis)

        while (true) {
            animate(
                initialValue = 0f,
                targetValue = -loopDistancePx,
                animationSpec = tween(durationMillis = durationMs, easing = LinearEasing),
            ) { value, _ ->
                offsetPx = value
            }
            // Reset do 0 jest niewidoczny bo kopia tekstu stoi dokładnie w tym miejscu
            offsetPx = 0f
        }
    }

    SubcomposeLayout(
        modifier = modifier
            .fillMaxWidth()
            .clipToBounds(),
    ) { constraints ->
        containerWidthPx = constraints.maxWidth

        val textPlaceable = subcompose("text") {
            Text(
                text = text,
                style = style,
                color = color,
                maxLines = 1,
                overflow = TextOverflow.Visible,
                softWrap = false,
            )
        }.first().measure(Constraints())

        // Kopia tekstu renderowana za oryginałem w odległości (textWidth + gap)
        val copyPlaceable = subcompose("copy") {
            Text(
                text = text,
                style = style,
                color = color,
                maxLines = 1,
                overflow = TextOverflow.Visible,
                softWrap = false,
            )
        }.first().measure(Constraints())

        textWidthPx = textPlaceable.width

        val gapPx = with(density) { gap.toPx() }.toInt()
        val xOffset = offsetPx.toInt()

        layout(width = containerWidthPx, height = textPlaceable.height) {
            if (needsScroll) {
                textPlaceable.placeRelative(x = xOffset, y = 0)
                copyPlaceable.placeRelative(x = xOffset + textWidthPx + gapPx, y = 0)
            } else {
                // Wyśrodkowanie gdy tekst się mieści – kopia nie potrzebna
                val centeredX = ((containerWidthPx - textWidthPx) / 2).coerceAtLeast(0)
                textPlaceable.placeRelative(x = centeredX, y = 0)
            }
        }
    }
}
