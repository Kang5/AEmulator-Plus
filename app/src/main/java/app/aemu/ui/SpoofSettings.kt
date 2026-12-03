/* Added for AEmulator Plus, 2026-12-03. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ListItem
import androidx.compose.material3.ListItemDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import app.aemu.R
import app.aemu.core.BatterySpoof
import app.aemu.core.BatteryTech
import app.aemu.core.DisplaySpoof
import app.aemu.core.HdrSupport
import app.aemu.core.VmSettings
import kotlin.math.roundToInt

/** A whole-number field with a unit; an empty box (or a value out of range) means "not spoofed" ([onValue] gets null). */
@Composable
private fun SpoofNumberField(label: String, value: Int, unset: Int, suffix: String, range: IntRange, modifier: Modifier = Modifier, onValue: (Int?) -> Unit) {
    var box by remember { mutableStateOf(if (value == unset) "" else value.toString()) }
    OutlinedTextField(
        value = box,
        onValueChange = { v ->
            val digits = v.filter(Char::isDigit).take(6)
            box = digits
            onValue(digits.toIntOrNull()?.takeIf { it in range })
        },
        label = { Text(label, maxLines = 1) },
        placeholder = { Text(stringResource(R.string.vs_spoof_default)) },
        suffix = { Text(suffix) },
        isError = box.isNotEmpty() && box.toIntOrNull()?.let { it in range } != true,
        singleLine = true,
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
        modifier = modifier,
    )
}

/**
 * Battery the guest reports: chemistry, temperature, voltage, capacity (the size) and charge cycles. The level and the charging
 * state keep following the phone (or the manual switch). Spoofed, not emulated: nothing drains faster or slower because of it.
 */
@Composable
internal fun BatterySpoofSettings(s: VmSettings, set: (VmSettings) -> Unit) {
    var menu by remember { mutableStateOf(false) }
    val tech = BatteryTech.parse(s.batteryTech)
    ListItem(
        headlineContent = { Text(stringResource(R.string.vs_battery_spoof)) },
        supportingContent = { Text(stringResource(R.string.vs_battery_spoof_sub)) },
        colors = ListItemDefaults.colors(containerColor = Color.Transparent),
    )
    ListItem(
        headlineContent = { Text(stringResource(R.string.vs_battery_tech)) },
        trailingContent = {
            Box {
                TextButton(onClick = { menu = true }) { Text(tech?.label ?: stringResource(R.string.vs_spoof_default)) }
                DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                    DropdownMenuItem(text = { Text(stringResource(R.string.vs_spoof_default)) }, onClick = { menu = false; set(s.copy(batteryTech = "")) })
                    BatteryTech.entries.forEach { e ->
                        DropdownMenuItem(text = { Text(e.label) }, onClick = { menu = false; set(s.copy(batteryTech = e.id)) })
                    }
                }
            }
        },
        colors = ListItemDefaults.colors(containerColor = Color.Transparent),
    )
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth().padding(top = 4.dp)) {
        SpoofNumberField(stringResource(R.string.vs_battery_capacity), s.batteryMah, 0, "mAh", 1..BatterySpoof.MAH_MAX, Modifier.weight(1f)) {
            set(s.copy(batteryMah = it ?: 0))
        }
        Spacer(Modifier.width(8.dp))
        SpoofNumberField(stringResource(R.string.vs_battery_voltage), s.batteryMv, 0, "mV", BatterySpoof.MV_MIN..BatterySpoof.MV_MAX, Modifier.weight(1f)) {
            set(s.copy(batteryMv = it ?: 0))
        }
    }
    Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth().padding(top = 4.dp)) {
        // temperature in degrees with one decimal; stored in tenths of a degree
        var temp by remember { mutableStateOf(if (s.batteryTempC10 == BatterySpoof.AUTO_TEMP) "" else "%.1f".format(java.util.Locale.US, s.batteryTempC10 / 10.0)) }
        OutlinedTextField(
            value = temp,
            onValueChange = { v ->
                val clean = v.filter { it.isDigit() || it == '.' || it == '-' }.take(6)
                temp = clean
                val c10 = clean.toDoubleOrNull()?.let { (it * 10).roundToInt() }
                set(s.copy(batteryTempC10 = if (c10 != null && c10 in BatterySpoof.TEMP_MIN_C10..BatterySpoof.TEMP_MAX_C10) c10 else BatterySpoof.AUTO_TEMP))
            },
            label = { Text(stringResource(R.string.vs_battery_temp), maxLines = 1) },
            placeholder = { Text(stringResource(R.string.vs_spoof_default)) },
            suffix = { Text("°C") },
            isError = temp.isNotEmpty() && s.batteryTempC10 == BatterySpoof.AUTO_TEMP,
            singleLine = true,
            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Decimal),
            modifier = Modifier.weight(1f),
        )
        Spacer(Modifier.width(8.dp))
        SpoofNumberField(stringResource(R.string.vs_battery_cycles), s.batteryCycles, -1, "", 0..BatterySpoof.CYCLES_MAX, Modifier.weight(1f)) {
            set(s.copy(batteryCycles = it ?: -1))
        }
    }
    Text(stringResource(R.string.vs_battery_spoof_note), style = MaterialTheme.typography.bodySmall, modifier = Modifier.padding(top = 4.dp, bottom = 4.dp))
}

/** Screen diagonal (turns the resolution into the pixels per inch the display reports) and the HDR types it claims. */
@Composable
internal fun DisplaySpoofSettings(s: VmSettings, api: Int, set: (VmSettings) -> Unit) {
    var menu by remember { mutableStateOf(false) }
    val hdr = HdrSupport.parse(s.hdr)
    ListItem(
        headlineContent = { Text(stringResource(R.string.vs_screen_size)) },
        supportingContent = {
            Column {
                Text(if (s.screenDiagonal10 == 0) stringResource(R.string.vs_spoof_default) else {
                    val dpi = DisplaySpoof.dpiMilli(s.width, s.height, s.screenDiagonal10) / 1000
                    DisplaySpoof.diagonalText(s.screenDiagonal10) + if (dpi > 0) " · $dpi ppi" else ""
                })
                // 0 = off, then 2.0" .. 15.0" in 0.1" steps
                Slider(
                    value = if (s.screenDiagonal10 == 0) 0f else s.screenDiagonal10.toFloat(),
                    onValueChange = { v ->
                        val d = v.roundToInt()
                        set(s.copy(screenDiagonal10 = if (d < DisplaySpoof.DIAGONAL_MIN_10) 0 else d.coerceAtMost(150)))
                    },
                    valueRange = (DisplaySpoof.DIAGONAL_MIN_10 - 10).toFloat()..150f,
                )
                Text(stringResource(R.string.vs_screen_size_sub), style = MaterialTheme.typography.bodySmall)
            }
        },
        colors = ListItemDefaults.colors(containerColor = Color.Transparent),
    )
    ListItem(
        headlineContent = { Text(stringResource(R.string.vs_hdr)) },
        supportingContent = { Text(stringResource(if (api >= 24) R.string.vs_hdr_sub else R.string.vs_hdr_old)) },
        trailingContent = {
            Box {
                TextButton(onClick = { menu = true }, enabled = api >= 24) { Text(hdr?.label ?: stringResource(R.string.vs_hdr_none)) }
                DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                    DropdownMenuItem(text = { Text(stringResource(R.string.vs_hdr_none)) }, onClick = { menu = false; set(s.copy(hdr = "")) })
                    HdrSupport.entries.forEach { e ->
                        DropdownMenuItem(text = { Text(e.label) }, onClick = { menu = false; set(s.copy(hdr = e.id)) })
                    }
                }
            }
        },
        colors = ListItemDefaults.colors(containerColor = Color.Transparent),
    )
}
