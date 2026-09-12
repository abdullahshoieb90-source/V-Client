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
        View chip = findViewById(R.id.about_github_chip);
        if (chip == null) return;
        // The repository URL lives in the about_footer_github string ("GitHub: <url>").
        String footer = getString(R.string.about_footer_github);
        int idx = footer.indexOf("https://");
        if (idx < 0) {
            chip.setVisibility(View.GONE);
            return;
        }
        final String repoUrl = footer.substring(idx).trim();
        chip.setOnClickListener(v -> {
            try {
                startActivity(new android.content.Intent(android.content.Intent.ACTION_VIEW, Uri.parse(repoUrl)));
            } catch (Exception ignored) {
            }
        });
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
