# Owner Web Page – Hosting & Use

Website files (keep them in the same folder):

| File | Purpose |
|---|---|
| `index.html` | The whole web page (billing + settings + Bluetooth) |
| `manifest.webmanifest` | Lets the owner "Add to Home screen" like an app |
| `sw.js` | Makes the page work offline after the first visit |
| `icon-192.png`, `icon-512.png` | Launcher icons for Chrome and Android |

Web Bluetooth only works on **https://** pages, so host the files on GitHub Pages (free).

## 1. Put it on GitHub Pages (one time, ~5 minutes)

1. Sign in at https://github.com (create a free account yourself).
2. Click **+ → New repository**. Name it `upi-display`, choose **Public**, then **Create repository**.
3. Click **uploading an existing file**, drag in the website files above, then **Commit changes**.
4. Open **Settings → Pages**. Under *Branch*, choose **main** and **/ (root)**, then **Save**.
5. After 1–2 minutes your page is live at:
   `https://<your-github-username>.github.io/upi-display/`

To update later, publish the changed files together. Bump the version suffix in `cacheName` in [sw.js](./sw.js) when changing any precached file so offline devices pick up the new copy on their next visit.

## 2. Owner's phone (Android + Chrome)

1. Turn on **Bluetooth** and **Location** (Android needs Location for Bluetooth scanning).
2. Open the link in **Chrome**.
3. In Chrome, tap **⋮ → Add to Home screen → Install** (or **Install app**). The installed web app opens without Chrome's address bar.
4. **First time:** hold **BOOT** on the display for 3 s, tap **Connect**, choose **UPI-QR-xxxx**, then type the 6-digit code shown on the display.
5. Go to **Settings**, create your **admin PIN**, then set your UPI ID, name and texts.
6. **Daily:** open the icon, tap **Connect**, type the amount, then tap **Show on display**.

Works on: Chrome / Edge / Samsung Internet on Android, and Chrome / Edge on Windows and Mac.
Does **not** work on: iPhone (Safari) or Firefox.

### Install from an APK instead

The Android build produces `android/UPI-Display.apk`, a sideloadable launcher. Transfer the APK to your phone and open it to install. Google Chrome must be installed and enabled. The launcher opens the [hosted UPI Display app](https://tuntunpadit.github.io/upi-display/) in a Chrome Custom Tab so the existing Web Bluetooth code can pair with the display. The APK does not bundle a native Bluetooth implementation or a separate copy of the website.

To rebuild on Windows, use a JDK and Android SDK Platform 35 plus Build-Tools 35; Android Studio is not required:

```powershell
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File .\android\build.ps1 `
  -PlatformJar "PATH\TO\android-35\android.jar" -BuildTools "PATH\TO\build-tools\35.0.0"
```

Keep the generated key and password in `android/.signing/` private and backed up together. Future APK updates must be signed with the same key.

## 3. Troubleshooting

| Problem | Fix |
|---|---|
| Display not in the Connect list | Bluetooth + Location on? Display powered? Is another phone already connected? (Only one at a time.) |
| "Pairing failed" | Hold BOOT 3 s on the display first, then connect within 60 s. |
| Connects, then drops after ~10 s | This phone isn't paired. Hold BOOT 3 s and connect again. |
| Worked before, fails after factory reset / "Remove all paired phones" | Android Settings → Bluetooth → UPI-QR-xxxx → **Forget**, then pair again. |
| "Settings are locked" | Enter the admin PIN. It locks again after 10 min without use. |
| "LOCKED 600s" | 5 wrong PINs. Wait 10 minutes. |
