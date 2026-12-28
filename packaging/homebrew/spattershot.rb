cask "spattershot" do
  version "1.0.1"
  sha256 "51ec6546c735b5cf4f90f474df8919356d231ecc84d52ba48e40fc8c596dda8b"

  url "https://github.com/ahmethacibalgil/spattershot/releases/download/v#{version}/SpatterShot-#{version}-arm64.dmg"
  name "SpatterShot"
  desc "0-Network macOS & Windows GPU auto-redact screenshot studio"
  homepage "https://github.com/ahmethacibalgil/spattershot"

  depends_on arch: :arm64
  depends_on macos: ">= :ventura"

  app "SpatterShot.app"

  postflight do
    # Remove quarantine automatically for ad-hoc signed builds prior to Developer ID notarization.
    system_command "/usr/bin/xattr",
                   args: ["-dr", "com.apple.quarantine", "#{appdir}/SpatterShot.app"],
                   must_succeed: false
  end

  zap trash: [
    "~/.cache/spattershot",
    "~/.config/spattershot",
  ]
end
