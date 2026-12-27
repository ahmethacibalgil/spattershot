cask "spattershot" do
  version "1.0.0"
  sha256 "1f6d4a722b56ded22cedc5b8241bb3ab1a04d0711072125cfc75416230e61603"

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
