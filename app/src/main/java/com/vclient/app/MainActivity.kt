@file:OptIn(androidx.compose.material3.ExperimentalMaterial3Api::class)

package com.vclient.app

import android.os.Bundle
import android.widget.Toast
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.background
import androidx.compose.foundation.border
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
import androidx.compose.material.icons.filled.Check
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Extension
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.Layers
import androidx.compose.material.icons.filled.Person
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.rememberModalBottomSheetState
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
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.activity.ComponentActivity
import androidx.lifecycle.ViewModelProvider
import com.vclient.app.data.model.Profile
import com.vclient.app.data.model.VersionMeta
import com.vclient.app.ui.components.VCard
import com.vclient.app.ui.components.VChip
import com.vclient.app.ui.components.VPrimaryButton
import com.vclient.app.ui.screens.HomeScreen
import com.vclient.app.ui.screens.ModulesScreen
import com.vclient.app.ui.screens.SettingsScreen
import com.vclient.app.ui.screens.VersionsScreen
import com.vclient.app.ui.theme.VClientTheme
import com.vclient.app.ui.theme.VColors
import com.vclient.app.ui.viewmodel.MainViewModel

enum class Destination(val label: String, val icon: ImageVector) {
    HOME("Home", Icons.Filled.Home),
    VERSIONS("Versions", Icons.Filled.Layers),
    MODULES("Add-ons", Icons.Filled.Extension),
    PROFILE("Profile", Icons.Filled.Person),
}

class MainActivity : ComponentActivity() {

    private lateinit var viewModel: MainViewModel

    // Which version the user tapped "install" for (waiting on their APK file).
    private var pendingApkVersion: VersionMeta? = null

    private val apkPicker =
        registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            val version = pendingApkVersion
            pendingApkVersion = null
            if (uri != null && version != null) {
                contentResolver.takePersistableUriPermission(
                    uri,
                    android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION,
                )
                viewModel.installVersion(version, uri)
            }
        }

    private val addonPicker =
        registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri != null) viewModel.importAddon(uri)
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        viewModel = ViewModelProvider(this)[MainViewModel::class.java]

        setContent {
            VClientTheme {
                AppRoot(
                    viewModel = viewModel,
                    onRequestApkImport = { version ->
                        pendingApkVersion = version
                        apkPicker.launch(arrayOf("application/vnd.android.package-archive"))
                    },
                    onRequestAddonImport = {
                        addonPicker.launch(arrayOf("*/*"))
                    },
                    onPlay = {
                        viewModel.play(this) { intent -> startActivity(intent) }
                    },
                )
            }
        }
    }

    override fun onResume() {
        super.onResume()
        viewModel.refreshGameInstalled()
    }
}

@Composable
private fun AppRoot(
    viewModel: MainViewModel,
    onRequestApkImport: (VersionMeta) -> Unit,
    onRequestAddonImport: () -> Unit,
    onPlay: () -> Unit,
) {
    val state by viewModel.state.collectAsState()
    val context = LocalContext.current
    var destination by remember { mutableStateOf(Destination.HOME) }

    var showProfileSheet by remember { mutableStateOf(false) }
    var showVersionPickerSheet by remember { mutableStateOf(false) }
    var showRenameDialog by remember { mutableStateOf(false) }

    // Toast passthrough
    LaunchedEffect(state.toast) {
        state.toast?.let {
            Toast.makeText(context, it, Toast.LENGTH_LONG).show()
            viewModel.consumeToast()
        }
    }

    Box(Modifier.fillMaxSize().background(VColors.Background)) {
        Column(Modifier.fillMaxSize()) {
            Box(Modifier.weight(1f)) {
                when (destination) {
                    Destination.HOME -> HomeScreen(
                        state = state,
                        onPlay = onPlay,
                        onOpenProfilePicker = { showProfileSheet = true },
                        onOpenSettingsFor = { destination = Destination.PROFILE },
                        humanSize = { p -> viewModel.profileStorageLabel(p) },
                    )
                    Destination.VERSIONS -> VersionsScreen(
                        state = state,
                        onRefresh = { viewModel.loadVersions() },
                        onRequestApkImport = onRequestApkImport,
                        onRemoveRuntime = { viewModel.removeRuntime(it) },
                    )
                    Destination.MODULES -> ModulesScreen(
                        state = state,
                        onImport = onRequestAddonImport,
                        onToggle = { pack, enabled -> viewModel.toggleAddon(pack, enabled) },
                        onDelete = { viewModel.deleteAddon(it) },
                        humanSize = { viewModel.humanSize(it) },
                    )
                    Destination.PROFILE -> SettingsScreen(
                        profile = state.selectedProfile,
                        onRename = { showRenameDialog = true },
                        onSetLaunchMethod = { viewModel.setLaunchMethod(it) },
                        onPinVersion = { showVersionPickerSheet = true },
                        onClearCache = { viewModel.clearCache() },
                        onDelete = {
                            state.selectedProfile?.let {
                                viewModel.deleteProfile(it.id)
                                destination = Destination.HOME
                            }
                        },
                    )
                }
            }
            BottomNav(destination) { destination = it }
        }

        // Install progress overlay
        AnimatedVisibility(
            visible = state.installProgress != null,
            enter = fadeIn(),
            exit = fadeOut(),
        ) {
            state.installProgress?.let { progress ->
                Box(
                    Modifier
                        .fillMaxSize()
                        .background(Color.Black.copy(alpha = 0.72f))
                        .clickable(enabled = false) { },
                    contentAlignment = Alignment.Center,
                ) {
                    VCard(Modifier.padding(32.dp)) {
                        Column(Modifier.padding(24.dp)) {
                            Text(
                                "Installing ${progress.versionName}",
                                style = MaterialTheme.typography.titleMedium,
                            )
                            Spacer(Modifier.height(6.dp))
                            Text(
                                progress.stage,
                                style = MaterialTheme.typography.bodyMedium,
                                color = VColors.TextSecondary,
                            )
                            Spacer(Modifier.height(14.dp))
                            LinearProgressIndicator(
                                progress = progress.progress,
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .height(8.dp)
                                    .clip(RoundedCornerShape(4.dp)),
                                color = VColors.Primary,
                                trackColor = VColors.SurfaceHigh,
                            )
                            Spacer(Modifier.height(8.dp))
                            Text(
                                "${(progress.progress * 100).toInt()}%  •  sandbox stays isolated",
                                style = MaterialTheme.typography.labelMedium,
                                color = VColors.TextFaint,
                            )
                        }
                    }
                }
            }
        }
    }

    // ────────────────────────── Sheets & dialogs ──────────────────────────

    if (showProfileSheet) {
        ProfileSheet(
            profiles = state.profiles,
            selectedId = state.selectedProfileId,
            onSelect = { viewModel.selectProfile(it) },
            onCreate = { name ->
                viewModel.createProfile(name)
                showProfileSheet = false
            },
            onDelete = { viewModel.deleteProfile(it) },
            humanSize = { p -> viewModel.profileStorageLabel(p) },
            onDismiss = { showProfileSheet = false },
        )
    }

    if (showVersionPickerSheet) {
        VersionPickerSheet(
            versions = state.versions,
            pinnedId = state.selectedProfile?.versionId,
            onPick = { id ->
                viewModel.setProfileVersion(id)
                showVersionPickerSheet = false
            },
            onDismiss = { showVersionPickerSheet = false },
        )
    }

    if (showRenameDialog) {
        RenameSheet(
            initial = state.selectedProfile?.name ?: "",
            onConfirm = { name ->
                state.selectedProfile?.let { viewModel.renameProfile(it.id, name) }
                showRenameDialog = false
            },
            onDismiss = { showRenameDialog = false },
        )
    }
}

@Composable
private fun BottomNav(current: Destination, onPick: (Destination) -> Unit) {
    Box(
        Modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp, vertical = 12.dp),
    ) {
        Row(
            Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(22.dp))
                .background(VColors.Surface)
                .border(1.dp, VColors.Border, RoundedCornerShape(22.dp))
                .padding(8.dp),
            horizontalArrangement = Arrangement.SpaceEvenly,
        ) {
            Destination.entries.forEach { dest ->
                val selected = dest == current
                Column(
                    Modifier
                        .clip(RoundedCornerShape(14.dp))
                        .clickable { onPick(dest) }
                        .padding(horizontal = 18.dp, vertical = 8.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Icon(
                        dest.icon,
                        dest.label,
                        tint = if (selected) VColors.Primary else VColors.TextFaint,
                        modifier = Modifier.size(22.dp),
                    )
                    Spacer(Modifier.height(2.dp))
                    Text(
                        dest.label,
                        style = MaterialTheme.typography.labelMedium,
                        color = if (selected) VColors.Primary else VColors.TextFaint,
                    )
                }
            }
        }
    }
}

@Composable
private fun ProfileSheet(
    profiles: List<Profile>,
    selectedId: String?,
    onSelect: (String) -> Unit,
    onCreate: (String) -> Unit,
    onDelete: (String) -> Unit,
    humanSize: (Profile) -> String,
    onDismiss: () -> Unit,
) {
    var newName by remember { mutableStateOf("") }
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        containerColor = VColors.SurfaceHigh,
        contentColor = VColors.TextPrimary,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
    ) {
        Column(Modifier.padding(horizontal = 20.dp).padding(bottom = 28.dp)) {
            Text("Profiles", style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Black)
            Text(
                "Every profile runs the game in its own isolated environment.",
                style = MaterialTheme.typography.bodyMedium,
                color = VColors.TextSecondary,
            )
            Spacer(Modifier.height(14.dp))
            LazyColumn(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                items(profiles, key = { it.id }) { profile ->
                    val selected = profile.id == selectedId
                    VCard(Modifier.border(
                        width = if (selected) 1.dp else 0.dp,
                        color = if (selected) VColors.Primary else Color.Transparent,
                        shape = MaterialTheme.shapes.large,
                    )) {
                        Row(
                            Modifier
                                .fillMaxWidth()
                                .clip(MaterialTheme.shapes.large)
                                .clickable { onSelect(profile.id) }
                                .padding(14.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Column(Modifier.weight(1f)) {
                                Text(profile.name, style = MaterialTheme.typography.titleMedium)
                                Text(
                                    "${profile.versionId ?: "no version"} • ${humanSize(profile)}",
                                    style = MaterialTheme.typography.bodyMedium,
                                    color = VColors.TextSecondary,
                                )
                            }
                            if (selected) {
                                Icon(Icons.Filled.Check, null, tint = VColors.Secondary)
                                Spacer(Modifier.width(8.dp))
                            }
                            Icon(
                                Icons.Filled.Close,
                                "Delete",
                                tint = VColors.TextFaint,
                                modifier = Modifier
                                    .size(20.dp)
                                    .clickable { onDelete(profile.id) },
                            )
                        }
                    }
                }
            }
            Spacer(Modifier.height(16.dp))
            Row(verticalAlignment = Alignment.CenterVertically) {
                OutlinedTextField(
                    value = newName,
                    onValueChange = { newName = it },
                    placeholder = { Text("New profile name") },
                    singleLine = true,
                    modifier = Modifier.weight(1f),
                    shape = RoundedCornerShape(12.dp),
                    colors = OutlinedTextFieldDefaults.colors(
                        focusedBorderColor = VColors.Primary,
                        unfocusedBorderColor = VColors.Border,
                        cursorColor = VColors.Primary,
                    ),
                )
                Spacer(Modifier.width(10.dp))
                VPrimaryButton(
                    text = "CREATE",
                    onClick = {
                        onCreate(newName.ifBlank { "Profile" })
                        newName = ""
                    },
                    modifier = Modifier.width(120.dp),
                )
            }
        }
    }
}

@Composable
private fun VersionPickerSheet(
    versions: List<VersionMeta>,
    pinnedId: String?,
    onPick: (String) -> Unit,
    onDismiss: () -> Unit,
) {
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        containerColor = VColors.SurfaceHigh,
        contentColor = VColors.TextPrimary,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
    ) {
        Column(Modifier.padding(horizontal = 20.dp).padding(bottom = 28.dp)) {
            Text("Pin a version", style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Black)
            Text(
                "The profile's sandbox binds to this game version.",
                style = MaterialTheme.typography.bodyMedium,
                color = VColors.TextSecondary,
            )
            Spacer(Modifier.height(14.dp))
            LazyColumn(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                items(versions.take(60), key = { it.id }) { version ->
                    val pinned = version.id == pinnedId
                    Row(
                        Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(12.dp))
                            .background(if (pinned) VColors.Primary.copy(alpha = 0.12f) else VColors.Surface)
                            .clickable { onPick(version.id) }
                            .padding(14.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Text(
                            version.name,
                            style = MaterialTheme.typography.titleMedium,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                            modifier = Modifier.weight(1f),
                        )
                        if (version.type == "release") {
                            VChip("STABLE", VColors.Secondary)
                        } else {
                            VChip("BETA", VColors.Warning)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun RenameSheet(
    initial: String,
    onConfirm: (String) -> Unit,
    onDismiss: () -> Unit,
) {
    var name by remember { mutableStateOf(initial) }
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        containerColor = VColors.SurfaceHigh,
        contentColor = VColors.TextPrimary,
    ) {
        Column(Modifier.padding(horizontal = 20.dp).padding(bottom = 28.dp)) {
            Text("Rename profile", style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Black)
            Spacer(Modifier.height(12.dp))
            OutlinedTextField(
                value = name,
                onValueChange = { name = it },
                singleLine = true,
                modifier = Modifier.fillMaxWidth(),
                shape = RoundedCornerShape(12.dp),
                colors = OutlinedTextFieldDefaults.colors(
                    focusedBorderColor = VColors.Primary,
                    unfocusedBorderColor = VColors.Border,
                    cursorColor = VColors.Primary,
                ),
            )
            Spacer(Modifier.height(14.dp))
            VPrimaryButton(
                text = "SAVE",
                onClick = { if (name.isNotBlank()) onConfirm(name.trim()) },
            )
        }
    }
}
