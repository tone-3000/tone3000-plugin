package com.TONE3000.TONE3000;

import android.content.Context;
import android.net.Uri;

import java.io.IOException;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

/** Writes a completed backup to the document granted by ACTION_CREATE_DOCUMENT. */
final class PresetDocuments {
    private PresetDocuments() {}

    // Called on a worker. Propagate write and close failures, including a full provider.
    static boolean exportBackup(Context context, String source, String destination) {
        try {
            Uri uri = Uri.parse(destination);
            if (!"content".equals(uri.getScheme())) return false;
            Path file = Paths.get(source);
            long size = Files.size(file);
            if (size == 0) return false;
            try (OutputStream out = context.getContentResolver().openOutputStream(uri, "wt")) {
                return out != null && Files.copy(file, out) == size;
            }
        } catch (IOException | RuntimeException error) {
            return false;
        }
    }
}
