package com.vclient.app.ui.screens

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material3.FloatingActionButton
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.vclient.app.data.model.AddonPack
import com.vclient.app.data.model.PackKind
import com.vclient.app.ui.components.VCard
import com.vclient.app.ui.components.VChip
import com.vclient.app.ui.theme.VColors
import com.vclient.app.ui.viewmodel.MainUiState

@Composable
fun ModulesScreen(
    state: MainUiState,
    onImport: () -> Unit,
    onToggle: (AddonPack, Boolean) -> Unit,
    onDelete: (AddonPack) -> Unit,
    humanSize: (Long) -> String,
) {
    val profileName = state.selectedProfile?.name

    Box(Modifier.fillMaxSize()) {
        if (profileName == null) {
            Column(
                Modifier.fillMaxSize(),
                verticalArrangement = Arrangement.Center,
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Text("📦", style = MaterialTheme.typography.displaySmall)
                Spacer(Modifier.height(8.dp))
                Text(
                    "Create a profile first — add-ons live inside each profile's sandbox.",
                    style = MaterialTheme.typography.bodyMedium,
                    color = VColors.TextSecondary,
                    textAlign = TextAlign.Center,
                    modifier = Modifier.padding(horizontal = 32.dp),
                )
            }
        } else {
            Column(
                Modifier
                    .fillMaxSize()
                    .padding(horizontal = 20.dp)
                    .padding(top = 12.dp),
            ) {
                Text("Add-ons", style = MaterialTheme.typography.headlineMedium, fontWeight = FontWeight.Black)
                Text(
                    "Packs installed for '$profileName' stay isolated from other profiles.",
                    style = MaterialTheme.typography.bodyMedium,
                    color = VColors.TextSecondary,
                )
                Spacer(Modifier.height(14.dp))

                if (state.addons.isEmpty()) {
                    Box(Modifier.weight(1f), contentAlignment = Alignment.Center) {
                        Column(horizontalAlignment = Alignment.CenterHorizontally) {
                            Text("🧩", style = MaterialTheme.typography.displaySmall)
                            Spacer(Modifier.height(8.dp))
                            Text(
                                "No add-ons yet.\nImport a .mcpack / .mcaddon / .zip to get started.",
                                style = MaterialTheme.typography.bodyMedium,
                                color = VColors.TextSecondary,
                                textAlign = TextAlign.Center,
                            )
                        }
                    }
                } else {
                    LazyColumn(
                        Modifier.weight(1f),
                        verticalArrangement = Arrangement.spacedBy(10.dp),
                    ) {
                        items(state.addons, key = { it.id }) { pack ->
                            AddonRow(pack, onToggle, onDelete, humanSize)
                        }
                        item { Spacer(Modifier.height(90.dp)) }
                    }
                }
            }
        }

        FloatingActionButton(
            onClick = onImport,
            modifier = Modifier
                .align(Alignment.BottomEnd)
                .padding(20.dp),
            containerColor = VColors.Primary,
            contentColor = VColors.TextPrimary,
            shape = RoundedCornerShape(16.dp),
        ) { Icon(Icons.Filled.Add, "Import add-on") }
    }
}

@Composable
private fun AddonRow(
    pack: AddonPack,
    onToggle: (AddonPack, Boolean) -> Unit,
    onDelete: (AddonPack) -> Unit,
    humanSize: (Long) -> String,
) {
    VCard {
        Row(
            Modifier
                .fillMaxWidth()
                .padding(horizontal = 14.dp, vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Column(Modifier.weight(1f)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(
                        pack.name,
                        style = MaterialTheme.typography.titleMedium,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f, fill = false),
                    )
                    Spacer(Modifier.width(8.dp))
                    VChip(
                        pack.kind.label.uppercase(),
                        when (pack.kind) {
                            PackKind.RESOURCE -> VColors.Secondary
                            PackKind.BEHAVIOR -> VColors.Primary
                            PackKind.SKINS -> VColors.Warning
                            PackKind.UNKNOWN -> VColors.TextSecondary
                        },
                    )
                }
                if (pack.description.isNotBlank()) {
                    Text(
                        pack.description,
                        style = MaterialTheme.typography.bodyMedium,
                        color = VColors.TextSecondary,
                        maxLines = 2,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
                Text(
                    humanSize(pack.sizeBytes),
                    style = MaterialTheme.typography.bodyMedium,
                    color = VColors.TextFaint,
                )
            }
            Spacer(Modifier.width(8.dp))
            Switch(
                checked = pack.enabled,
                onCheckedChange = { onToggle(pack, it) },
                colors = SwitchDefaults.colors(
                    checkedThumbColor = VColors.Background,
                    checkedTrackColor = VColors.Secondary,
                    uncheckedThumbColor = VColors.TextSecondary,
                    uncheckedTrackColor = VColors.SurfaceHigh,
                ),
            )
            Icon(
                Icons.Filled.Delete,
                "Delete",
                tint = VColors.TextFaint,
                modifier = Modifier
                    .size(20.dp)
                    .clickable { onDelete(pack) },
            )
        }
    }
}
