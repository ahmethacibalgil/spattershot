cask "spattershot" do
  version "1.1.2"
  sha256 "eedc98a1d85eee001e1aab0b12b2fc0b456d7794c132198b5706f4b87eaae06d"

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
