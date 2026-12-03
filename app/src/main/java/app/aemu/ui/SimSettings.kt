/* AEmulator Super Plus, 2026-10-11: fake SIM card settings. GPL-3.0; see LICENSE and NOTICE.md. */
package app.aemu.ui

import androidx.compose.foundation.layout.Box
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
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import app.aemu.R
import app.aemu.core.GuestImage
import app.aemu.core.OperatorPreset
import app.aemu.core.SimApns
import app.aemu.core.SimCard
import app.aemu.core.SimCards
import app.aemu.core.VmPaths
import app.aemu.core.VmSettings
import java.text.Collator

private data class OperatorMenuEntry(val preset: OperatorPreset, val country: String, val hasApn: Boolean)

/** SIM slot(s) of the fake modem: inserted or not, operator (preset or codes), phone number; dual SIM. */
@Composable
internal fun SimSection(img: GuestImage, s: VmSettings, set: (VmSettings) -> Unit) {
    val ctx = LocalContext.current
    val locale = LocalConfiguration.current.locales[0]
    val apns = remember(img.id, img.api) { SimApns.firmwareOperators(VmPaths(ctx, img.id).root, img.api) }
    val presets = remember(ctx, locale, apns) {
        val collator = Collator.getInstance(locale).apply { strength = Collator.SECONDARY }
        val order = compareBy<OperatorMenuEntry> { !it.hasApn }
            .thenBy(collator) { it.country }
            .thenBy(collator) { it.preset.name }
            .thenBy { it.preset.mcc }
            .thenBy { it.preset.mnc }

        SimCards.PRESETS.map { preset ->
            OperatorMenuEntry(preset, SimCards.countryLabel(ctx, preset), (preset.mcc to preset.mnc) in apns)
        }.sortedWith(order)
    }

    SimFields(stringResource(R.string.vs_sim_present), s.sim, presets) { set(s.copy(sim = it)) }
    Toggle(stringResource(R.string.vs_dual_sim), stringResource(R.string.vs_dual_sim_sub), s.dualSim) { set(s.copy(dualSim = it)) }
    if (s.dualSim) SimFields(stringResource(R.string.vs_sim2_present), s.sim2, presets) { set(s.copy(sim2 = it)) }
}

@Composable
private fun SimFields(title: String, sim: SimCard, presets: List<OperatorMenuEntry>, set: (SimCard) -> Unit) {
    val partial = (sim.mcc.isNotEmpty() || sim.mnc.isNotEmpty()) && !SimCard.codeValid(sim.mcc, sim.mnc)

    Toggle(title, stringResource(R.string.vs_sim_present_sub), sim.present) { set(sim.copy(present = it)) }
    if (!sim.present) return
    OperatorPicker(sim, presets) { p ->
        set(if (p == null) sim.copy(operator = "", mcc = "", mnc = "") else sim.copy(operator = p.name, mcc = p.mcc, mnc = p.mnc))
    }
    OutlinedTextField(value = sim.operator, onValueChange = { set(sim.copy(operator = SimCard.cleanOperator(it))) },
        label = { Text(stringResource(R.string.vs_sim_name)) }, placeholder = { Text(SimCard.DEFAULT_OPERATOR) }, singleLine = true,
        modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp))
    Row(Modifier.fillMaxWidth()) {
        OutlinedTextField(value = sim.mcc, onValueChange = { set(sim.copy(mcc = SimCard.cleanMcc(it))) },
            label = { Text("MCC") }, singleLine = true, isError = partial,
            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number), modifier = Modifier.weight(1f))
        Spacer(Modifier.width(8.dp))
        OutlinedTextField(value = sim.mnc, onValueChange = { set(sim.copy(mnc = SimCard.cleanMnc(it))) },
            label = { Text("MNC") }, singleLine = true, isError = partial,
            keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number), modifier = Modifier.weight(1f))
    }
    if (partial) Text(stringResource(R.string.vs_sim_code_error), color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
    OutlinedTextField(value = sim.number, onValueChange = { set(sim.copy(number = SimCard.cleanNumber(it))) },
        label = { Text(stringResource(R.string.vs_sim_number)) }, placeholder = { Text("+351912345678") }, singleLine = true,
        supportingText = { Text(stringResource(R.string.vs_sim_number_sub)) },
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Phone),
        modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp))
}

/** Real operators; the ones this firmware has an internet APN for come first, marked with a check. */
@Composable
private fun OperatorPicker(sim: SimCard, presets: List<OperatorMenuEntry>, pick: (OperatorPreset?) -> Unit) {
    var open by remember { mutableStateOf(false) }
    val matches = SimCards.PRESETS.filter { it.mcc == sim.mcc && it.mnc == sim.mnc }
    val current = matches.firstOrNull { it.name == sim.operator } ?: matches.firstOrNull()

    ListItem(
        headlineContent = { Text(stringResource(R.string.vs_sim_preset)) },
        supportingContent = { Text(stringResource(R.string.vs_sim_preset_sub)) },
        trailingContent = {
            Box {
                TextButton(onClick = { open = true }) {
                    Text(current?.name ?: if (sim.mcc.isEmpty() && sim.mnc.isEmpty()) stringResource(R.string.vs_sim_default) else "${sim.mcc}-${sim.mnc}")
                }
                DropdownMenu(expanded = open, onDismissRequest = { open = false }) {
                    DropdownMenuItem(text = { Text(stringResource(R.string.vs_sim_default)) }, onClick = { open = false; pick(null) })
                    presets.forEach { entry ->
                        val preset = entry.preset

                        DropdownMenuItem(text = { Text("${if (entry.hasApn) "✓ " else ""}${entry.country} · ${preset.name} (${preset.mcc}-${preset.mnc})") },
                            onClick = { open = false; pick(preset) })
                    }
                }
            }
        },
        colors = ListItemDefaults.colors(containerColor = Color.Transparent),
        modifier = Modifier.fillMaxWidth(),
    )
}
