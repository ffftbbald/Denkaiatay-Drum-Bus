set -e
A="build/Denkaiatay_artefacts/Release"
mkdir -p stage/Library/Audio/Plug-Ins/VST3 stage/Applications out
cp -R "$A/VST3/Denkaiatay Drum Bus.vst3" stage/Library/Audio/Plug-Ins/VST3/
cp -R "$A/Standalone/Denkaiatay Drum Bus.app" stage/Applications/
# stop macOS installing over a copy it finds somewhere else
pkgbuild --analyze --root stage parts.plist
for i in 0 1; do plutil -replace $i.BundleIsRelocatable -bool NO parts.plist; done
pkgbuild --root stage --component-plist parts.plist --identifier com.denkaiatay.drumbus --version 0.1.0 --install-location / out/Denkaiatay-Drum-Bus-Mac.pkg
