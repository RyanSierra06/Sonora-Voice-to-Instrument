# Install Sonora

Download the installer for your platform from the **Assets** below:

- **macOS (Apple Silicon):** `Sonora-macOS-arm64.pkg`
- **Windows (64-bit):** `Sonora-Setup-x64.exe`

Both installers show a **one-time security prompt** the first time you run them —
Sonora isn't Apple-notarized or Windows code-signed yet (both require paid
developer certificates). This is expected, it is **not** a virus warning, and you
approve it exactly once; the installed app launches normally afterward.

---

## macOS (Apple Silicon)

The **first time** you open the `.pkg`, macOS shows *"Apple could not verify… is
free of malware."* Approve it once — no Terminal needed:

1. In that dialog, click **Done** (do **not** click "Move to Trash").
2. Open the Apple menu () → **System Settings** → **Privacy & Security**, and
   scroll down to the **Security** section.
3. You'll see *"Sonora-macOS-arm64.pkg was blocked to protect your Mac."* —
   click **Open Anyway**, then confirm with your password or Touch ID.
4. Double-click `Sonora-macOS-arm64.pkg` again and this time click **Open**.
   The installer launches.

Click through **Continue → Install**. The installer downloads ~1–2 GB of
instruments and soundfonts while the progress bar reads **"Running package
scripts"**, so give it a few minutes. Then launch **Sonora** from Applications
or the Dock — no warning this time.

> On an Intel Mac, build from source instead — see the
> [README](https://github.com/RyanSierra06/Sonora-Voice-to-Instrument#option-b--build-and-install-from-source).

## Windows (64-bit)

The **first time** you run `Sonora-Setup-x64.exe`, **SmartScreen** may show
*"Windows protected your PC"* with *"Publisher: Unknown publisher."* This is the
exact Windows equivalent of the macOS prompt above — SmartScreen flags any
installer that isn't code-signed and hasn't yet earned a download reputation.
Approve it once:

1. In that dialog, click **More info**.
2. Click **Run anyway**. The installer launches.

(If your browser also flags the download, choose **Keep** / **Keep anyway** when
downloading.)

Click through the installer. At the end it downloads ~1–2 GB of instruments and
soundfonts, so give it a few minutes (you can untick that step and the content
is fetched on first use instead). A bundled Python and FluidSynth are included —
nothing else to install. Then launch **Sonora** from the Start menu or Desktop
shortcut — no warning this time.
