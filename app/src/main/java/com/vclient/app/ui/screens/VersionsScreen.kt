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
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.CheckCircle
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.FileDownload
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ScrollableTabRow
import androidx.compose.material3.Tab
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.vclient.app.data.model.InstallState
import com.vclient.app.data.model.VersionMeta
import com.vclient.app.ui.components.VCard
import com.vclient.app.ui.components.VChip
import com.vclient.app.ui.theme.VColors
import com.vclient.app.ui.viewmodel.MainUiState

@Composable
fun VersionsScreen(
    state: MainUiState,
    onRefresh: () -> Unit,
    onRequestApkImport: (VersionMeta) -> Unit,
    onRemoveRuntime: (String) -> Unit,
) {
    val tabs = remember(state.versionsByType) {
        listOf("All", "Stable", "Beta")
    }
    var selectedTab by remember { mutableIntStateOf(0) }

    Column(
        Modifier
            .fillMaxSize()
            .padding(horizontal = 20.dp)
            .padding(top = 12.dp),
    ) {
        Row(
            Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text("Versions", style = MaterialTheme.typography.headlineMedium, fontWeight = FontWeight.Black)
            IconButton(onClick = onRefresh) {
                Icon(Icons.Filled.Refresh, "Refresh", tint = VColors.TextSecondary)
            }
        }
        Text(
            "Each version installs into its own isolated runtime.",
            style = MaterialTheme.typography.bodyMedium,
            color = VColors.TextSecondary,
        )

        Spacer(Modifier.height(12.dp))

        ScrollableTabRow(
            selectedTabIndex = selectedTab,
            containerColor = VColors.Surface,
            contentColor = VColors.TextPrimary,
            edgePadding = 0.dp,
            indicator = {},
            divider = {},
            modifier = Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(12.dp))
                .background(VColors.Surface),
        ) {
            tabs.forEachIndexed { index, title ->
                val selected = index == selectedTab
                Tab(
                    selected = selected,
                    onClick = { selectedTab = index },
                    modifier = Modifier
                        .padding(4.dp)
                        .clip(RoundedCornerShape(10.dp))
                        .background(if (selected) VColors.Primary.copy(alpha = 0.18f) else VColors.SurfaceHigh),
                    text = {
                        Text(
                            title,
                            style = MaterialTheme.typography.labelMedium,
                            color = if (selected) VColors.Primary else VColors.TextSecondary,
                        )
                    },
                )
            }
        }

        Spacer(Modifier.height(12.dp))

        when {
            state.versionsLoading -> Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                CircularProgressIndicator(color = VColors.Primary)
            }
            state.versionsError != null -> Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    Text("⚠️", style = MaterialTheme.typography.displaySmall)
                    Spacer(Modifier.height(8.dp))
                    Text(
                        state.versionsError ?: "Unknown error",
                        style = MaterialTheme.typography.bodyMedium,
                        color = VColors.Danger,
                    )
                }
            }
            else -> {
                val filter = tabs[selectedTab]
                val list = when (filter) {
                    "Stable" -> state.versions.filter { it.type == "release" }
                    "Beta" -> state.versions.filter { it.type != "release" }
                    else -> state.versions
                }
                LazyColumn(Modifier.fillMaxSize(), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    items(list.take(120), key = { it.id }) { version ->
                        VersionRow(
                            version = version,
                            installState = state.installStates[version.id] ?: InstallState.NOT_INSTALLED,
                            pinned = state.selectedProfile?.versionId == version.id,
                            onInstall = { onRequestApkImport(version) },
                            onRemove = { onRemoveRuntime(version.id) },
                        )
                    }
                    item { Spacer(Modifier.height(80.dp)) }
                }
            }
        }
    }
}

@Composable
private fun VersionRow(
    version: VersionMeta,
    installState: InstallState,
    pinned: Boolean,
    onInstall: () -> Unit,
    onRemove: () -> Unit,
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
                        version.name,
                        style = MaterialTheme.typography.titleMedium,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f, fill = false),
                    )
                    Spacer(Modifier.width(8.dp))
                    if (version.type == "release") {
                        VChip("STABLE", VColors.Secondary)
                    } else {
                        VChip("BETA", VColors.Warning)
                    }
                    if (pinned) {
                        Spacer(Modifier.width(6.dp))
                        VChip("PINNED", VColors.Primary)
                    }
                }
                Spacer(Modifier.height(2.dp))
                Text(
                    version.releaseTime.take(10),
                    style = MaterialTheme.typography.bodyMedium,
                    color = VColors.TextFaint,
                )
            }
            Spacer(Modifier.width(10.dp))
            when (installState) {
                InstallState.READY -> Row(verticalAlignment = Alignment.CenterVertically) {
                    Icon(Icons.Filled.CheckCircle, "Installed", tint = VColors.Secondary, modifier = Modifier.size(22.dp))
                    IconButton(onClick = onRemove) {
                        Icon(Icons.Filled.Delete, "Remove", tint = VColors.TextFaint, modifier = Modifier.size(20.dp))
                    }
                }
                InstallState.INSTALLING -> CircularProgressIndicator(
                    modifier = Modifier.size(22.dp),
                    color = VColors.Primary,
                    strokeWidth = 2.dp,
                )
                InstallState.ERROR -> IconButton(onClick = onInstall) {
                    Icon(Icons.Filled.FileDownload, "Retry", tint = VColors.Danger)
                }
                InstallState.NOT_INSTALLED -> IconButton(onClick = onInstall) {
                    Icon(Icons.Filled.FileDownload, "Install", tint = VColors.Primary)
                }
            }
        }
    }
}
