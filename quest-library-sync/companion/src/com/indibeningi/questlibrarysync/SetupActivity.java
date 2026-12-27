package com.indibeningi.questlibrarysync;
import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.widget.Toast;

/** Give Beat Saber visibility of this helper without modifying the game's APK. */
public final class SetupActivity extends Activity {
    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        grantUriPermission("com.beatgames.beatsaber", Uri.parse("content://com.indibeningi.questlibrarysync.status/lease"), Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        Toast.makeText(this, "Library Sync: protection ready for Beat Saber", Toast.LENGTH_LONG).show();
        finish();
    }
}
