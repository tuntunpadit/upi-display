package dev.tuntunpadit.upidisplay;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;

public final class MainActivity extends Activity {
    private static final String START_URL = "https://tuntunpadit.github.io/upi-display/";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        Intent launch = new Intent(Intent.ACTION_VIEW, Uri.parse(START_URL));
        launch.setPackage("com.android.chrome");

        // A null session still requests a Chrome Custom Tab without binding to a service.
        Bundle customTab = new Bundle();
        customTab.putBinder("android.support.customtabs.extra.SESSION", null);
        launch.putExtras(customTab);

        try {
            startActivity(launch);
            finish();
        } catch (ActivityNotFoundException error) {
            new AlertDialog.Builder(this)
                    .setTitle("Google Chrome required")
                    .setMessage("Install or enable Google Chrome, then open UPI Display again.")
                    .setPositiveButton(android.R.string.ok, (dialog, button) -> finish())
                    .setOnCancelListener(dialog -> finish())
                    .show();
        }
    }
}
