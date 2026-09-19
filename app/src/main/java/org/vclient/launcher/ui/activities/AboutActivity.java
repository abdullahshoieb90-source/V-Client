package org.vclient.launcher.ui.activities;

import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Bundle;
import android.view.View;
import android.widget.TextView;

import org.vclient.launcher.R;
import org.vclient.launcher.ui.animation.DynamicAnim;

public class AboutActivity extends BaseActivity {

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_about);
        setupNavBar();

        showAppVersion();
        setupGitHubLink();

        DynamicAnim.applyPressScaleRecursively(findViewById(android.R.id.content));
    }

    private void setupNavBar() {
        setActiveNavTab(R.id.nav_tab_about);
        findViewById(R.id.nav_tab_about).setOnClickListener(v -> {});
    }

    private void setupGitHubLink() {
        // Open Source card removed — about_github_chip no longer exists.
        // Kept as no-op to avoid R.id resolution failure; About now shows
        // single full-width Contribute card only.
    }

    private void showAppVersion() {
        TextView versionView = findViewById(R.id.about_version);
        if (versionView == null) return;
        try {
            String localVersion = getPackageManager()
                    .getPackageInfo(getPackageName(), 0).versionName;
            versionView.setText(getString(R.string.version_prefix) + localVersion);
        } catch (PackageManager.NameNotFoundException ignored) {
        }
    }
}
