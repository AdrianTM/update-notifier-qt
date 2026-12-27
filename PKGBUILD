pkgname=update-notifier-qt
pkgver=26.11
pkgrel=1
pkgdesc="Qt-based update notifier tray for Arch Linux"
arch=("x86_64")
license=("GPL")
depends=("qt6-base" "qt6-svg" "dbus" "polkit" "pacman")
makedepends=("cmake" "ninja" "qt6-tools")
install=update-notifier-qt.install
source=()
sha256sums=()

# makepkg may clean its src/ directory. Keep that separate from the project's sources.
if [[ ${BUILDDIR:-} -ef ${startdir:-} ]]; then
  BUILDDIR="$startdir/build/makepkg"
fi

build() {
  # Reconfigure with the current recipe version even when reusing the build directory.
  cmake -G Ninja -S "$startdir" -B "$srcdir/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DAPP_VERSION="${pkgver}-${pkgrel}"
  cmake --build "$srcdir/build"
}

package() {
  cd "$srcdir/build"
  DESTDIR="${pkgdir}" ninja install

  # Create symlink to enable tray service globally (package-managed)
  install -dm755 "${pkgdir}/usr/lib/systemd/user/graphical-session.target.wants"
  ln -s ../update-notifier-tray.service \
    "${pkgdir}/usr/lib/systemd/user/graphical-session.target.wants/update-notifier-tray.service"
}
