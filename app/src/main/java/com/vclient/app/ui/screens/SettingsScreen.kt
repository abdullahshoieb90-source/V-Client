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
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Edit
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.foundation.clickable
import androidx.compose.ui.graphics.Color
import com.vclient.app.data.model.LaunchMethod
import com.vclient.app.data.model.Profile
import com.vclient.app.ui.components.SectionHeader
import com.vclient.app.ui.components.VCard
import com.vclient.app.ui.components.VGhostButton
import com.vclient.app.ui.theme.VColors

@Composable
fun SettingsScreen(
    profile: Profile?,
    onRename: () -> Unit,
    onSetLaunchMethod: (LaunchMethod) -> Unit,
    onPinVersion: () -> Unit,
    onClearCache: () -> Unit,
    onDelete: () -> Unit,
) {
    if (profile == null) {
        Column(
            Modifier.fillMaxSize(),
            verticalArrangement = Arrangement.Center,
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Text("⚙️", style = MaterialTheme.typography.displaySmall)
            Spacer(Modifier.height(8.dp))
            Text(
                "Select or create a profile to manage its sandbox.",
                style = MaterialTheme.typography.bodyMedium,
                color = VColors.TextSecondary,
            )
        }
        return
    }

    Column(
        Modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(horizontal = 20.dp)
            .padding(top = 12.dp),
    ) {
        Text("Profile", style = MaterialTheme.typography.headlineMedium, fontWeight = FontWeight.Black)
        Text(
            "Sandbox ${profile.id}",
            style = MaterialTheme.typography.bodyMedium,
            color = VColors.TextFaint,
        )
        Spacer(Modifier.height(16.dp))

        SectionHeader("Identity")
        VCard {
            var name by remember(profile.id) { mutableStateOf(profile.name) }
            Column(Modifier.padding(16.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        Text("Name", style = MaterialTheme.typography.bodyMedium, color = VColors.TextSecondary)
                        Text(name, style = MaterialTheme.typography.titleMedium)
                    }
                    Icon(Icons.Filled.Edit, null, tint = VColors.TextSecondary)
                    Spacer(Modifier.width(12.dp))
                    VGhostButton("RENAME", onClick = onRename)
                }
                Spacer(Modifier.height(10.dp))
                Row(
                    Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(10.dp))
                        .background(VColors.SurfaceHigh)
                        .clickable { onPinVersion() }
                        .padding(12.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Column(Modifier.weight(1f)) {
                        Text("Game version", style = MaterialTheme.typography.bodyMedium, color = VColors.TextSecondary)
                        Text(profile.versionId ?: "Not pinned", style = MaterialTheme.typography.titleMedium)
                    }
                    Text("CHANGE", style = MaterialTheme.typography.labelMedium, color = VColors.Primary)
                }
            }
        }

        Spacer(Modifier.height(18.dp))
        SectionHeader("Launch method")
        LaunchMethod.entries.forEach { method ->
            val selected = profile.launchMethod == method
            VCard(Modifier.padding(bottom = 10.dp)) {
                Row(
                    Modifier
                        .fillMaxWidth()
                        .clip(MaterialTheme.shapes.large)
                        .clickable { onSetLaunchMethod(method) }
                        .padding(16.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Column(Modifier.weight(1f)) {
                        Text(method.title, style = MaterialTheme.typography.titleMedium)
                        Text(
                            method.subtitle,
                            style = MaterialTheme.typography.bodyMedium,
                            color = VColors.TextSecondary,
                        )
                    }
                    Spacer(Modifier.width(12.dp))
                    Box(
                        Modifier
                            .clip(RoundedCornerShape(999.dp))
                            .background(if (selected) VColors.Secondary else VColors.SurfaceHigh)
                            .padding(horizontal = 10.dp, vertical = 5.dp),
                    ) {
                        Text(
                            if (selected) "ACTIVE" else "OFF",
                            style = MaterialTheme.typography.labelMedium,
                            color = if (selected) Color(0xFF06231C) else VColors.TextFaint,
                        )
                    }
                }
            }
        }

        Spacer(Modifier.height(8.dp))
        SectionHeader("Maintenance", color = VColors.Danger)
        VCard {
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                VGhostButton("CLEAR PROFILE CACHE", onClick = onClearCache)
                VGhostButton("DELETE PROFILE + SANDBOX", danger = true, onClick = onDelete)
            }
        }
        Spacer(Modifier.height(24.dp))
    }
}
