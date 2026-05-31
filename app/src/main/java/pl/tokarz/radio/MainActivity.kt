package pl.tokarz.radio

import android.os.Bundle
import android.view.KeyEvent
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.viewModels
import androidx.compose.animation.Crossfade
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.clickable
import androidx.compose.foundation.focusable
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.activity.compose.BackHandler
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.TextButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import coil.compose.AsyncImagePainter
import coil.compose.rememberAsyncImagePainter
import androidx.compose.ui.text.TextStyle

class MainActivity : ComponentActivity() {
    private val viewModel: RadioViewModel by viewModels()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            val state by viewModel.uiState.collectAsState()
            var showExitDialog by remember { mutableStateOf(false) }
            RadioTheme {
                RadioScreen(
                    state = state,
                    onQueryChange = viewModel::setQuery,
                    onStationClick = viewModel::selectStation,
                    onPrevious = viewModel::previousStation,
                    onNext = viewModel::nextStation,
                    onToggle = viewModel::togglePlayback,
                    onShowList = viewModel::setShowStationList,
                    onSelectFavorite = viewModel::selectFavorite,
                    onSetFavorite = viewModel::setFavorite,
                )
                if (showExitDialog) {
                    ExitDialog(
                        onConfirm = { finish() },
                        onDismiss = { showExitDialog = false },
                    )
                }
                BackHandler {
                    showExitDialog = true
                }
            }
        }
    }

    private val pendingFavoriteSlot = mutableSetOf<Int>()

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        return when (keyCode) {
            KeyEvent.KEYCODE_CHANNEL_UP -> {
                viewModel.nextStation()
                true
            }
            KeyEvent.KEYCODE_CHANNEL_DOWN -> {
                viewModel.previousStation()
                true
            }
            in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> {
                if (event?.repeatCount == 0) {
                    val slot = keyCode - KeyEvent.KEYCODE_0
                    pendingFavoriteSlot.add(slot)
                    event.startTracking()
                }
                true
            }
            else -> super.onKeyDown(keyCode, event)
        }
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent?): Boolean {
        return when (keyCode) {
            in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> {
                val slot = keyCode - KeyEvent.KEYCODE_0
                if (pendingFavoriteSlot.remove(slot)) {
                    viewModel.selectFavorite(slot)
                }
                true
            }
            else -> super.onKeyUp(keyCode, event)
        }
    }

    override fun onKeyLongPress(keyCode: Int, event: KeyEvent?): Boolean {
        return when (keyCode) {
            in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> {
                val slot = keyCode - KeyEvent.KEYCODE_0
                pendingFavoriteSlot.remove(slot)
                viewModel.setFavorite(slot)
                true
            }
            else -> super.onKeyLongPress(keyCode, event)
        }
    }
}

@Composable
private fun RadioTheme(content: @Composable () -> Unit) {
    MaterialTheme(
        colorScheme = MaterialTheme.colorScheme.copy(
            background = Color(0xFF18191F),
            surface = Color(0xFF252731),
            primary = Color(0xFF2F7BFF),
            onPrimary = Color.White,
            onSurface = Color(0xFFE7ECFF),
        ),
        content = content,
    )
}

@Composable
private fun RadioScreen(
    state: RadioUiState,
    onQueryChange: (String) -> Unit,
    onStationClick: (Station) -> Unit,
    onPrevious: () -> Unit,
    onNext: () -> Unit,
    onToggle: () -> Unit,
    onShowList: (Boolean) -> Unit,
    onSelectFavorite: (Int) -> Unit,
    onSetFavorite: (Int) -> Unit,
) {
    val startFocusRequester = remember { FocusRequester() }

    Surface(
        modifier = Modifier.fillMaxSize(),
        color = Color(0xFF18191F),
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(horizontal = 28.dp, vertical = 28.dp),
        ) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .height(230.dp),
                horizontalArrangement = Arrangement.spacedBy(24.dp),
            ) {
                Column(
                    modifier = Modifier
                        .fillMaxHeight()
                        .weight(1f),
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .weight(1f),
                        horizontalArrangement = Arrangement.spacedBy(24.dp),
                    ) {
                        ControlPanel(
                            state = state,
                            onQueryChange = onQueryChange,
                            onPrevious = onPrevious,
                            onNext = onNext,
                            onToggle = onToggle,
                            startFocusRequester = startFocusRequester,
                            modifier = Modifier
                                .fillMaxHeight()
                                .width(150.dp),
                        )

                        MetadataPanel(
                            state = state,
                            onStationClick = onStationClick,
                            onShowList = onShowList,
                            startFocusRequester = startFocusRequester,
                            modifier = Modifier
                                .fillMaxHeight()
                                .weight(1f),
                        )
                    }

                    FavoriteButtons(
                        favorites = state.favorites,
                        currentStation = state.currentStation,
                        onSelect = onSelectFavorite,
                        onSet = onSetFavorite,
                        modifier = Modifier.fillMaxWidth(),
                    )
                }

                ArtworkPanel(
                    state = state,
                    modifier = Modifier
                        .fillMaxHeight()
                        .width(230.dp),
                )
            }

            SpectrumPlaceholder(
                modifier = Modifier
                    .fillMaxWidth()
                    .weight(1f)
                    .padding(top = 10.dp),
            )
        }
    }
}

@Composable
private fun ControlPanel(
    state: RadioUiState,
    onQueryChange: (String) -> Unit,
    onPrevious: () -> Unit,
    onNext: () -> Unit,
    onToggle: () -> Unit,
    startFocusRequester: FocusRequester,
    modifier: Modifier = Modifier,
) {
    val nextFocusRequester = remember { FocusRequester() }

    LaunchedEffect(Unit) {
        startFocusRequester.requestFocus()
    }

    Column(modifier = modifier) {
        Row(
            modifier = Modifier
                .fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            RadioButton(text = "−", onClick = onPrevious, modifier = Modifier.weight(1f), fontSize = 32.sp)
            RadioButton(
                text = "+",
                onClick = onNext,
                modifier = Modifier
                    .weight(1f)
                    .focusRequester(nextFocusRequester),
                fontSize = 32.sp,
            )
        }

        RadioButton(
            text = if (state.isPlaying) "STOP" else "START",
            onClick = onToggle,
            modifier = Modifier
                .fillMaxWidth()
                .padding(top = 10.dp)
                .focusRequester(startFocusRequester)
                .focusProperties {
                    up = nextFocusRequester
                },
        )

        val keyboardController = androidx.compose.ui.platform.LocalSoftwareKeyboardController.current
        val textFieldFocusRequester = remember { FocusRequester() }

        OutlinedTextField(
            value = state.query,
            onValueChange = onQueryChange,
            singleLine = true,
            placeholder = { Text("Szukaj") },
            keyboardOptions = androidx.compose.foundation.text.KeyboardOptions(
                imeAction = androidx.compose.ui.text.input.ImeAction.Search,
            ),
            modifier = Modifier
                .fillMaxWidth()
                .padding(top = 10.dp)
                .height(58.dp)
                .focusRequester(textFieldFocusRequester)
                .onFocusChanged { focusState ->
                    if (focusState.isFocused) {
                        keyboardController?.hide()
                    }
                }
                .onKeyEvent { keyEvent ->
                    if (keyEvent.type == KeyEventType.KeyDown &&
                        (keyEvent.key == Key.Enter || keyEvent.key == Key.DirectionCenter)
                    ) {
                        keyboardController?.show()
                        true
                    } else {
                        false
                    }
                },
        )
    }
}

@Composable
private fun RadioButton(text: String, onClick: () -> Unit, modifier: Modifier = Modifier, fontSize: androidx.compose.ui.unit.TextUnit = 16.sp) {
    Button(
        onClick = onClick,
        modifier = modifier.height(48.dp),
        colors = ButtonDefaults.buttonColors(
            containerColor = Color(0xFF252B38),
            contentColor = Color(0xFFE7ECFF),
        ),
        shape = RoundedCornerShape(6.dp),
    ) {
        Text(text = text, fontSize = fontSize, fontWeight = FontWeight.Bold)
    }
}

@Composable
private fun StationRow(station: Station, selected: Boolean, onClick: () -> Unit, modifier: Modifier = Modifier) {
    var isFocused by remember { mutableStateOf(false) }
    val bg = when {
        selected -> Color(0xFF2F7BFF)
        isFocused -> Color(0xFF2A3550)
        else -> Color(0xFF242630)
    }
    val fg = if (selected || isFocused) Color.White else Color(0xFFD7DEF5)
    val borderColor = when {
        selected -> Color(0xFF75A6FF)
        isFocused -> Color(0xFF2F7BFF)
        else -> Color(0xFF343846)
    }
    Box(
        modifier = modifier
            .fillMaxWidth()
            .height(46.dp)
            .clip(RoundedCornerShape(6.dp))
            .background(bg)
            .border(1.dp, borderColor, RoundedCornerShape(6.dp))
            .onFocusChanged { isFocused = it.isFocused }
            .focusable()
            .clickable(onClick = onClick),
        contentAlignment = Alignment.Center,
    ) {
        MarqueeText(
            text = station.name,
            color = fg,
            style = TextStyle(fontSize = 15.sp),
            pauseMillis = 500L,
            speedDpPerSec = 50f,
        )
    }
}

@Composable
private fun MetadataPanel(
    state: RadioUiState,
    onStationClick: (Station) -> Unit,
    onShowList: (Boolean) -> Unit,
    startFocusRequester: FocusRequester,
    modifier: Modifier = Modifier,
) {
    val listState = rememberLazyListState()
    val currentItemFocusRequester = remember { FocusRequester() }
    val displayedStations = if (state.query.isBlank()) state.stations else state.filteredStations

    LaunchedEffect(state.showStationList, state.currentIndex) {
        if (state.showStationList && displayedStations.isNotEmpty()) {
            val firstVisible = (state.currentIndex - 2).coerceAtLeast(0)
            listState.scrollToItem(firstVisible)
            kotlinx.coroutines.delay(50)
            runCatching { currentItemFocusRequester.requestFocus() }
        }
    }

    Column(
        modifier = modifier
            .fillMaxWidth(),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        if (!state.showStationList) {
            // ── CLOSED: trigger row + metadata ──────────────────────────
            val triggerStation = state.currentStation
            if (triggerStation != null) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(48.dp)
                        .clip(RoundedCornerShape(6.dp))
                        .background(Color(0xFF242630))
                        .border(1.dp, Color(0xFF343846), RoundedCornerShape(6.dp))
                        .onFocusChanged { if (it.isFocused) onShowList(true) }
                        .focusable(),
                    contentAlignment = Alignment.Center,
                ) {
                    MarqueeText(
                        text = triggerStation.name,
                        color = Color(0xFFD7DEF5),
                        style = TextStyle(fontSize = 15.sp),
                        pauseMillis = 500L,
                        speedDpPerSec = 50f,
                    )
                }
                Spacer(Modifier.height(12.dp))
            }

            MarqueeText(
                text = state.displayArtist.ifBlank { "Radio Tokarz TV" },
                color = Color(0xFF2F7BFF),
                style = TextStyle(fontSize = 32.sp, fontWeight = FontWeight.Bold),
                pauseMillis = 500L,
                speedDpPerSec = 60f,
            )
            Spacer(Modifier.height(8.dp))
            MarqueeText(
                text = state.displayTitle,
                color = Color(0xFFDDE6FF),
                style = TextStyle(fontSize = 25.sp),
                pauseMillis = 500L,
                speedDpPerSec = 75f,
            )
            Spacer(Modifier.height(10.dp))
            Text(
                text = listOf(
                    state.status,
                    state.currentStation?.codec.orEmpty(),
                    state.streamBitrate.takeIf { it > 0 }?.let { "$it kbps" }
                        ?: state.currentStation?.bitrate?.takeIf { it > 0 }?.let { "$it kbps" }
                        ?: "",
                    state.streamSampleRate.takeIf { it > 0 }?.let { "$it Hz" } ?: "",
                ).filter { it.isNotBlank() }.joinToString("  "),
                color = Color(0xFF7EA6FF),
                fontSize = 14.sp,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
                textAlign = TextAlign.Center,
                modifier = Modifier.fillMaxWidth(),
            )
        } else {
            // ── OPEN: full-height station list, D-pad left closes ───────
            LazyColumn(
                state = listState,
                contentPadding = PaddingValues(0.dp),
                verticalArrangement = Arrangement.spacedBy(4.dp),
                modifier = Modifier
                    .fillMaxWidth()
                    .fillMaxHeight()
                    .onKeyEvent { keyEvent ->
                        if (keyEvent.type == KeyEventType.KeyDown &&
                            keyEvent.key == Key.DirectionLeft
                        ) {
                            onShowList(false)
                            startFocusRequester.requestFocus()
                            true
                        } else {
                            false
                        }
                    },
            ) {
                itemsIndexed(displayedStations) { index, station ->
                    val rowModifier = if (index == state.currentIndex) {
                        Modifier.focusRequester(currentItemFocusRequester)
                    } else {
                        Modifier
                    }
                    StationRow(
                        station = station,
                        selected = station.url == state.currentStation?.url,
                        onClick = {
                            onStationClick(station)
                            startFocusRequester.requestFocus()
                        },
                        modifier = rowModifier,
                    )
                }
            }
        }
    }
}

@Composable
private fun ArtworkPanel(state: RadioUiState, modifier: Modifier = Modifier) {
    Box(
        contentAlignment = Alignment.TopEnd,
    ) {
        Crossfade(targetState = state.artUri, label = "artwork") { uri ->
            if (uri != null) {
                val painter = rememberAsyncImagePainter(uri)
                Box(
                    modifier = Modifier
                        .size(230.dp)
                        .clip(RoundedCornerShape(6.dp))
                        .background(Color(0xFF252731)),
                    contentAlignment = Alignment.Center,
                ) {
                    Image(
                        painter = painter,
                        contentDescription = null,
                        contentScale = if (painter.state is AsyncImagePainter.State.Success) ContentScale.Fit else ContentScale.Crop,
                        modifier = Modifier.fillMaxSize(),
                    )
                }
            } else {
                InitialsArtwork(state.currentStation?.name.orEmpty())
            }
        }
    }
}

@Composable
private fun InitialsArtwork(stationName: String) {
    val initials = stationName
        .split(Regex("\\s+"))
        .filter { it.isNotBlank() }
        .take(2)
        .joinToString("") { it.first().uppercaseChar().toString() }
        .ifBlank { "RT" }

    Box(
        modifier = Modifier
            .size(230.dp)
            .clip(RoundedCornerShape(6.dp))
            .background(Color(0xFF252731))
            .border(1.dp, Color(0xFF343846), RoundedCornerShape(6.dp)),
        contentAlignment = Alignment.Center,
    ) {
        Text(text = initials, color = Color(0xFF2F7BFF), fontSize = 56.sp, fontWeight = FontWeight.Bold)
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun FavoriteButtons(
    favorites: Map<Int, Station>,
    currentStation: Station?,
    onSelect: (Int) -> Unit,
    onSet: (Int) -> Unit,
    modifier: Modifier = Modifier,
) {
    Row(
        modifier = modifier.height(48.dp),
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        (0..9).forEach { slot ->
            val station = favorites[slot]
            val isCurrentStation = station != null && station.url == currentStation?.url
            val bgColor = when {
                isCurrentStation -> Color(0xFF2F7BFF)
                station != null -> Color(0xFF1A3060)
                else -> Color(0xFF252B38)
            }
            var longPressHandled by remember { mutableStateOf(false) }
            Button(
                onClick = {
                    if (!longPressHandled) onSelect(slot)
                    longPressHandled = false
                },
                modifier = Modifier
                    .weight(1f)
                    .height(48.dp)
                    .clip(RoundedCornerShape(6.dp))
                    .combinedClickable(
                        onClick = {
                            if (!longPressHandled) onSelect(slot)
                            longPressHandled = false
                        },
                        onLongClick = {
                            longPressHandled = true
                            onSet(slot)
                        },
                    )
                    .onKeyEvent { keyEvent ->
                        val isDpadOk = keyEvent.key == Key.Enter || keyEvent.key == Key.DirectionCenter
                        if (isDpadOk && keyEvent.type == KeyEventType.KeyDown && keyEvent.nativeKeyEvent.repeatCount > 0) {
                            longPressHandled = true
                            onSet(slot)
                            true
                        } else {
                            false
                        }
                    },
                colors = ButtonDefaults.buttonColors(
                    containerColor = bgColor,
                    contentColor = Color(0xFFE7ECFF),
                ),
                shape = RoundedCornerShape(6.dp),
            ) {
                Text(text = "$slot", fontSize = 16.sp, fontWeight = FontWeight.Bold)
            }
        }
    }
}

@Composable
private fun ExitDialog(onConfirm: () -> Unit, onDismiss: () -> Unit) {
    val confirmFocusRequester = remember { FocusRequester() }

    LaunchedEffect(Unit) {
        confirmFocusRequester.requestFocus()
    }

    BackHandler { onDismiss() }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("Zamknąć aplikację?") },
        text = { Text("Czy na pewno chcesz zamknąć?") },
        confirmButton = {
            Button(
                onClick = onConfirm,
                modifier = Modifier.focusRequester(confirmFocusRequester),
                colors = ButtonDefaults.buttonColors(
                    containerColor = Color(0xFF2F7BFF),
                    contentColor = Color.White,
                ),
                shape = RoundedCornerShape(6.dp),
            ) {
                Text("Tak", fontSize = 16.sp, fontWeight = FontWeight.Bold)
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text("Nie", fontSize = 16.sp, color = Color(0xFF7EA6FF))
            }
        },
        containerColor = Color(0xFF252731),
        titleContentColor = Color(0xFFE7ECFF),
        textContentColor = Color(0xFFB0B8D0),
    )
}

@Composable
private fun SpectrumPlaceholder(modifier: Modifier = Modifier) {
    Box(
        modifier = modifier
            .clip(RoundedCornerShape(6.dp))
            .background(Color(0xFF111218))
            .border(1.dp, Color(0xFF2B3040), RoundedCornerShape(6.dp)),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = "wersja 9",
            color = Color.White,
            fontSize = 18.sp,
            textAlign = TextAlign.Center,
        )
    }
}
