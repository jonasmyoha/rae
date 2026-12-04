// Android's half of lib/Keychain (docs/keychain.md, compiler/runtime/runtime_keychain_android.h):
// a small secret kept by service and account, encrypted with AES-GCM under a key that lives in the
// Android Keystore (one key a service, made on the first store, never exportable), the result in a
// file of the app's no-backup folder (Context.getNoBackupFilesDir: Android's auto-backup and
// device-to-device transfer never copy it, which is right, since the key does not move to another
// phone and a copied secret could not be decrypted there).
//
// Platform reason: the Keystore and javax.crypto are Java only; the NDK has neither. Each method is
// one store, read or delete; what an error means is Rae's (the status codes are the ones lib/Keychain
// maps: Apple's OSStatus numbers).
package org.rae.app;

import android.content.Context;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;

public final class RaeKeychain {
  // lib/Keychain's codes: Apple's errSecItemNotFound, errSecIO (-36), errSecDecode (-26275)
  private static final int OK = 0;
  private static final int NOT_FOUND = -25300;
  private static final int IO_FAILED = -36;
  private static final int UNREADABLE = -26275;
  // the file: a format byte (1), the 12-byte IV, then the ciphertext with its 16-byte tag
  private static final int FORMAT = 1;
  private static final int IV_BYTES = 12;
  private static final String KEYSTORE = "AndroidKeyStore";

  // A read's status when it returned null, per thread (C asks right after the read, on its thread)
  private static final ThreadLocal<Integer> lastStatus = ThreadLocal.withInitial(() -> OK);

  private RaeKeychain() {}

  private static String hex(String text) {
    StringBuilder out = new StringBuilder();
    for (byte b : text.getBytes(StandardCharsets.UTF_8)) out.append(String.format("%02x", b & 255));
    return out.toString();
  }

  private static File itemFile(Context context, String service, String account) {
    File folder = new File(new File(context.getNoBackupFilesDir(), "raeKeychain"), hex(service));
    return new File(folder, hex(account));
  }

  private static String keyAlias(String service) {
    return "rae.keychain." + service;
  }

  // The service's key, made when `create` and there is none; null when there is none
  private static SecretKey key(String service, boolean create) throws Exception {
    KeyStore store = KeyStore.getInstance(KEYSTORE);
    store.load(null);
    KeyStore.Entry entry = store.getEntry(keyAlias(service), null);
    if (entry instanceof KeyStore.SecretKeyEntry) return ((KeyStore.SecretKeyEntry) entry).getSecretKey();
    if (!create) return null;
    KeyGenerator generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, KEYSTORE);
    generator.init(new KeyGenParameterSpec.Builder(keyAlias(service),
        KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
        .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
        .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
        .setKeySize(256)
        .build());
    return generator.generateKey();
  }

  // Store `secret` (replacing what was there): 0, or a negative status
  public static int store(Context context, String service, String account, byte[] secret) {
    try {
      SecretKey secretKey = key(service, true);
      Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
      cipher.init(Cipher.ENCRYPT_MODE, secretKey);
      // the account is authenticated with the secret, so a file renamed to another account fails
      cipher.updateAAD(account.getBytes(StandardCharsets.UTF_8));
      byte[] sealed = cipher.doFinal(secret);
      byte[] iv = cipher.getIV();
      File file = itemFile(context, service, account);
      File folder = file.getParentFile();
      if (!folder.isDirectory() && !folder.mkdirs()) return IO_FAILED;
      File temporary = new File(folder, file.getName() + ".new");
      try (FileOutputStream out = new FileOutputStream(temporary)) {
        out.write(FORMAT);
        out.write(iv);
        out.write(sealed);
        out.getFD().sync();
      }
      return temporary.renameTo(file) ? OK : IO_FAILED;
    } catch (Exception error) {
      return IO_FAILED;
    }
  }

  // The secret, or null (`lastStatus()` says why)
  public static byte[] read(Context context, String service, String account) {
    lastStatus.set(OK);
    File file = itemFile(context, service, account);
    if (!file.isFile()) {
      lastStatus.set(NOT_FOUND);
      return null;
    }
    try {
      byte[] all = new byte[(int) file.length()];
      try (FileInputStream in = new FileInputStream(file)) {
        int at = 0;
        while (at < all.length) {
          int got = in.read(all, at, all.length - at);
          if (got < 0) break;
          at += got;
        }
      }
      if (all.length < 1 + IV_BYTES + 16 || all[0] != FORMAT) {
        lastStatus.set(UNREADABLE);
        return null;
      }
      SecretKey secretKey = key(service, false);
      if (secretKey == null) {
        // the key is gone (the app's data was restored onto another phone): the secret is lost
        lastStatus.set(UNREADABLE);
        return null;
      }
      Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
      cipher.init(Cipher.DECRYPT_MODE, secretKey, new GCMParameterSpec(128, all, 1, IV_BYTES));
      cipher.updateAAD(account.getBytes(StandardCharsets.UTF_8));
      return cipher.doFinal(all, 1 + IV_BYTES, all.length - 1 - IV_BYTES);
    } catch (Exception error) {
      lastStatus.set(UNREADABLE);
      return null;
    }
  }

  public static int lastStatus() {
    return lastStatus.get();
  }

  // Delete the secret: 0, or NOT_FOUND when there was none (the service's key stays for its others)
  public static int delete(Context context, String service, String account) {
    File file = itemFile(context, service, account);
    if (!file.isFile()) return NOT_FOUND;
    return file.delete() ? OK : IO_FAILED;
  }
}
