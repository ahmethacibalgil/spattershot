cask "spattershot" do
  version "1.1.4"
  sha256 "efdd6d67cd2b2c85cdfb6b31ecc390531cdcc5d5af85c43c4f12cfdbc76d8bdc"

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
