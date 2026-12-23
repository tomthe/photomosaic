package io.github.tomthe.photomosaic.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import io.github.tomthe.photomosaic.MainViewModel
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.roundToInt

private val STEPS = listOf(100, 200, 500, 1_000, 2_000, 3_000, 5_000, 7_500, 10_000, 15_000, 20_000, 30_000, 50_000, 100_000)

fun number(n: Int) = String.format(Locale.getDefault(), "%,d", n)

/** Says which photos are used, for instance "The latest 5,000 of 30,214 photos". */
fun whichPhotos(vm: MainViewModel) =
    if (vm.photos.size < vm.library.size) "The latest ${number(vm.photos.size)} of ${number(vm.library.size)} photos" else "All ${number(vm.library.size)} photos on this phone"

/** Whether it makes sense to choose. */
fun canChooseLatest(vm: MainViewModel) = vm.library.size > STEPS[0]

/** Lets the user restrict the app to the latest photos. */
@Composable
fun LatestDialog(vm: MainViewModel, close: () -> Unit) {
    val all = vm.library
    val steps = remember(all) { STEPS.filter { it < all.size } + all.size }
    var at by remember(all) { mutableIntStateOf(steps.indexOfFirst { it >= vm.photos.size }.coerceAtLeast(0)) }
    val count = steps[at]
    AlertDialog(
        close, title = { Text("Photos to use") },
        confirmButton = { TextButton({ vm.useLatest(if (count == all.size) 0 else count); close() }) { Text("Use these") } },
        dismissButton = { TextButton(close) { Text("Cancel") } },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(if (count == all.size) "All ${number(count)} photos" else "The latest ${number(count)} photos", style = MaterialTheme.typography.titleMedium)
                Slider(
                    at.toFloat(), { at = it.roundToInt() }, Modifier.semantics { contentDescription = "Number of photos" },
                    valueRange = 0f..steps.lastIndex.toFloat(), steps = (steps.size - 2).coerceAtLeast(0),
                )
                val oldest = remember(count) { SimpleDateFormat("LLLL yyyy", Locale.getDefault()).format(Date(all[count - 1].taken)) }
                Text("They go back to $oldest and need about ${number((count * 26L / 1000).toInt().coerceAtLeast(1))} MB in the app.")
                Text(
                    "More photos make better mosaics, fewer are ready sooner. What the app has already read stays ready if you choose fewer.",
                    style = MaterialTheme.typography.bodySmall,
                )
            }
        },
    )
}
