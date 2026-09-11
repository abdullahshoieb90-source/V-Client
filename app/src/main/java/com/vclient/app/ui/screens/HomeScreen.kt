package com.vclient.app.ui.screens

import androidx.compose.foundation.background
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
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Edit
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.vclient.app.data.model.LaunchMethod
import com.vclient.app.data.model.Profile
import com.vclient.app.ui.components.StatusDot
import com.vclient.app.ui.components.VCard
import com.vclient.app.ui.components.VChip
import com.vclient.app.ui.components.VLogo
import com.vclient.app.ui.components.VPrimaryButton
import com.vclient.app.ui.components.VGhostButton
import com.vclient.app.ui.theme.VColors
import com.vclient.app.ui.viewmodel.MainUiState

@Composable
fun HomeScreen(
    state: MainUiState,
    onPlay: () -> Unit,
    onOpenProfilePicker: () -> Unit,
    onOpenSettingsFor: (Profile) -> Unit,
    humanSize: (Profile) -> String,
) {
    val profile = state.selectedProfile

    Column(
        modifier = Modifier
            .fillMaxSize()
            .padding(horizontal = 20.dp)
            .padding(top = 12.dp),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            VLogo()
            Box(
                modifier = Modifier
                    .clip(RoundedCornerShape(999.dp))
                    .background(VColors.SurfaceHigh)
                    .padding(horizontal = 12.dp, vertical = 7.dp),
            ) {
                StatusDot(
                    color = if (state.gameInstalled) VColors.Secondary else VColors.Warning,
                    label = if (state.gameInstalled) "GAME DETECTED" else "NO GAME",
                )
            }
        }

        Spacer(Modifier.height(22.dp))

        if (profile == null) {
            EmptyState(onOpenProfilePicker)
        } else {
            ProfileHero(profile, state, onOpenProfilePicker, onOpenSettingsFor, humanSize)
            Spacer(Modifier.height(16.dp))
            VPrimaryButton(
                text = "PLAY",
                icon = Icons.Filled.PlayArrow,
                onClick = onPlay,
            )
            Spacer(Modifier.height(14.dp))
            VCard(Modifier.padding(0.dp)) {
                SandboxInfo(profile, state)
            }
        }

        Spacer(Modifier.height(18.dp))
        SessionLog(state.logs)
    }
}

@Composable
private fun ProfileHero(
    profile: Profile,
    state: MainUiState,
    onOpenProfilePicker: () -> Unit,
    onOpenSettingsFor: (Profile) -> Unit,
    humanSize: (Profile) -> String,
) {
    VCard {
        Column(Modifier.padding(18.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Box(
                    Modifier
                        .size(46.dp)
                        .clip(RoundedCornerShape(14.dp))
                        .background(Brush.linearGradient(listOf(VColors.PrimaryDim, VColors.Primary))),
                    contentAlignment = Alignment.Center,
                ) {
                    Text(
                        profile.name.take(1).uppercase(),
                        style = MaterialTheme.typography.titleLarge,
                        fontWeight = FontWeight.Black,
                        color = VColors.TextPrimary,
                    )
                }
                Spacer(Modifier.width(12.dp))
                Column(Modifier.weight(1f)) {
                    Text(
                        profile.name,
                        style = MaterialTheme.typography.titleLarge,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    Text(
                        "Sandbox ${profile.id} • ${humanSize(profile)}",
                        style = MaterialTheme.typography.bodyMedium,
                        color = VColors.TextSecondary,
                    )
                }
                IconButton(onClick = { onOpenSettingsFor(profile) }) {
                    Icon(Icons.Filled.Edit, null, tint = VColors.TextSecondary)
                }
            }
            Spacer(Modifier.height(12.dp))
            Row(verticalAlignment = Alignment.CenterVertically) {
                VChip(profile.versionId ?: "No version", VColors.Secondary)
                Spacer(Modifier.width(8.dp))
                VChip(
                    if (profile.launchMethod == LaunchMethod.SYSTEM_APP) "System app" else "APK install",
                    VColors.Primary,
                )
                Spacer(Modifier.weight(1f))
                Text(
                    "SWITCH",
                    style = MaterialTheme.typography.labelMedium,
                    color = VColors.TextFaint,
                )
                IconButton(onClick = onOpenProfilePicker) {
                    Icon(Icons.Filled.KeyboardArrowDown, null, tint = VColors.TextSecondary)
                }
            }
        }
    }
}

@Composable
private fun SandboxInfo(profile: Profile, state: MainUiState) {
    Column(Modifier.padding(16.dp)) {
        Text(
            "ISOLATED ENVIRONMENT",
            style = MaterialTheme.typography.labelMedium,
            color = VColors.TextFaint,
        )
        Spacer(Modifier.height(10.dp))
        InfoRow("Worlds, settings & cache", "Fully separated from other profiles")
        InfoRow("Add-ons", "${state.addons.count { it.enabled }} enabled / ${state.addons.size} installed")
        InfoRow("Version", profile.versionId ?: "Not pinned yet")
    }
}

@Composable
private fun InfoRow(label: String, value: String) {
    Row(
        Modifier
            .fillMaxWidth()
            .padding(vertical = 5.dp),
        horizontalArrangement = Arrangement.SpaceBetween,
    ) {
        Text(label, style = MaterialTheme.typography.bodyMedium, color = VColors.TextSecondary)
        Text(
            value,
            style = MaterialTheme.typography.bodyMedium,
            fontWeight = FontWeight.SemiBold,
        )
    }
}

@Composable
private fun SessionLog(logs: List<String>) {
    val listState = rememberLazyListState()
    LaunchedEffect(logs.size) {
        if (logs.isNotEmpty()) listState.animateScrollToItem(logs.size - 1)
    }
    Column(Modifier.fillMaxSize()) {
        Text(
            "SESSION LOG",
            style = MaterialTheme.typography.labelMedium,
            color = VColors.TextFaint,
        )
        Spacer(Modifier.height(8.dp))
        VCard(Modifier.weight(1f)) {
            if (logs.isEmpty()) {
                Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                    Text(
                        "Everything V-Client does is logged here.",
                        style = MaterialTheme.typography.bodyMedium,
                        color = VColors.TextFaint,
                        textAlign = TextAlign.Center,
                        modifier = Modifier.padding(20.dp),
                    )
                }
            } else {
                LazyColumn(
                    state = listState,
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(14.dp),
                ) {
                    items(logs) { line ->
                        Text(
                            line,
                            style = MaterialTheme.typography.bodyMedium.copy(
                                fontFamily = FontFamily.Monospace,
                                fontSize = MaterialTheme.typography.bodyMedium.fontSize * 0.92f,
                            ),
                            color = VColors.TextSecondary,
                            modifier = Modifier.padding(vertical = 2.dp),
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun EmptyState(onOpenProfilePicker: () -> Unit) {
    VCard {
        Column(
            Modifier
                .fillMaxWidth()
                .padding(28.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Text("🕹️", style = MaterialTheme.typography.displaySmall)
            Spacer(Modifier.height(10.dp))
            Text("No profile yet", style = MaterialTheme.typography.titleLarge)
            Spacer(Modifier.height(6.dp))
            Text(
                "Create a sandboxed profile to run Minecraft Bedrock in its own isolated environment.",
                style = MaterialTheme.typography.bodyMedium,
                color = VColors.TextSecondary,
                textAlign = TextAlign.Center,
            )
            Spacer(Modifier.height(16.dp))
            VGhostButton("CREATE PROFILE", onClick = onOpenProfilePicker)
        }
    }
}
