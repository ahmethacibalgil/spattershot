Name:           spattershot
Version:        %{?_spatter_version}%{!?_spatter_version:1.1.5}
Release:        1%{?dist}
Summary:        0-Network GPU auto-redact screenshot studio
License:        MIT
URL:            https://github.com/ahmethacibalgil/spattershot

Requires:       gtk3 >= 3.24
Requires:       gdk-pixbuf2
Requires:       pango
Requires:       cairo
Requires:       dbus-libs
Requires:       libpng
Requires:       libxcb
Requires:       vulkan-loader
Recommends:     mesa-vulkan-drivers
Recommends:     tesseract
Recommends:     tesseract-langpack-eng
Recommends:     tesseract-langpack-tur
Recommends:     wl-clipboard
Recommends:     xclip
Recommends:     grim
Recommends:     slurp
Recommends:     xdg-desktop-portal
Recommends:     gtk-layer-shell
Recommends:     xdotool

%description
SpatterShot captures screen areas, windows, full displays, and scrolling views,
detects sensitive data locally with OCR, and renders GPU annotations with zero
network access and metadata-free exports.

%install
rm -rf %{buildroot}
mkdir -p %{buildroot}/usr/bin
mkdir -p %{buildroot}/usr/share/applications
mkdir -p %{buildroot}/usr/share/metainfo
mkdir -p %{buildroot}/usr/share/icons/hicolor/512x512/apps
mkdir -p %{buildroot}/usr/share/licenses/%{name}
install -m 0755 %{_sourcedir}/spattershot %{buildroot}/usr/bin/spattershot
install -m 0644 %{_sourcedir}/spattershot.desktop %{buildroot}/usr/share/applications/spattershot.desktop
install -m 0644 %{_sourcedir}/spattershot.metainfo.xml %{buildroot}/usr/share/metainfo/spattershot.metainfo.xml
install -m 0644 %{_sourcedir}/spattershot.png %{buildroot}/usr/share/icons/hicolor/512x512/apps/spattershot.png
install -m 0644 %{_sourcedir}/LICENSE %{buildroot}/usr/share/licenses/%{name}/LICENSE

%files
%license /usr/share/licenses/%{name}/LICENSE
/usr/bin/spattershot
/usr/share/applications/spattershot.desktop
/usr/share/metainfo/spattershot.metainfo.xml
/usr/share/icons/hicolor/512x512/apps/spattershot.png

%changelog
* Fri Jan 01 2027 Ahmet Faruk Hacibalgil - 1.1.5-1
- Reads text that was skipped before and finds more secrets; captures the right monitor

* Wed Dec 30 2026 Ahmet Faruk Hacibalgil - 1.1.4-1
- Finds secrets in long and very large images; calls an image clean only after a finished scan

* Tue Dec 29 2026 Ahmet Faruk Hacibalgil - 1.1.3-1
- Open images from Finder while the app is running; open folders without a shell on Linux

* Mon Dec 28 2026 Ahmet Faruk Hacibalgil - 1.1.2-1
- Finds many more secrets, also in text that Tesseract misreads

* Mon Dec 28 2026 Ahmet Faruk Hacibalgil - 1.1.1-1
- Shared Blood panels, color picker, ruler, QR reading, Recent Captures

* Mon Dec 28 2026 Ahmet Faruk Hacibalgil - 1.0.1-1
- Working Linux editor, smooth zoom, clearer settings, quick menu fixes

* Sun Dec 27 2026 Ahmet Faruk Hacibalgil - 1.0.0-1
- Initial Linux package release (Wayland + X11, local OCR, 0-Network)
