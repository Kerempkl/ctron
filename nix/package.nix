# ctron as a Nix package. Everything is installed by the Makefile's own
# `install` target (binary, ctron-toggle, man page, completions); the
# contrib helpers are added here with their FHS paths pointed at the store.
{ lib, stdenv, pkg-config, notcurses, findutils, coreutils, systemd, src }:

stdenv.mkDerivation (finalAttrs: {
  pname = "ctron";
  # the root VERSION file is the one place the version is written
  version = lib.trim (builtins.readFile (src + "/VERSION"));
  inherit src;

  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ notcurses ];

  # plain Makefile (no configure); it honours stdenv CFLAGS. STRIP=0: the
  # fixup phase strips. PPT_WRAPPER: /usr/local does not exist on NixOS,
  # so the SMU wrapper ctron probes is the one in this package.
  makeFlags = [
    "PREFIX=${placeholder "out"}"
    "STRIP=0"
    "PPT_WRAPPER=${placeholder "out"}/libexec/ctron-ppt"
  ];

  doCheck = true;
  checkTarget = "test";

  postInstall = ''
    install -Dm644 contrib/ctron.desktop $out/share/applications/ctron.desktop

    # root SMU door (SECURITY.md 4.3). The ryzenadj fallback is looked up
    # where a system-wide install puts it; absent means exit 3, as upstream.
    install -Dm755 contrib/ctron-ppt $out/libexec/ctron-ppt
    substituteInPlace $out/libexec/ctron-ppt \
      --replace-fail "RYZENADJ=/usr/bin/ryzenadj" \
                     "RYZENADJ=/run/current-system/sw/bin/ryzenadj"

    # sysfs group-write (SECURITY.md 4.6). udev runs RUN+= without a PATH,
    # so every tool is an absolute store path.
    install -Dm644 contrib/99-ctron.rules $out/lib/udev/rules.d/99-ctron.rules
    substituteInPlace $out/lib/udev/rules.d/99-ctron.rules \
      --replace-fail "/usr/bin/find" "${findutils}/bin/find" \
      --replace-fail "/usr/bin/chgrp" "${coreutils}/bin/chgrp" \
      --replace-fail "/usr/bin/chmod" "${coreutils}/bin/chmod" \
      --replace-fail "/usr/bin/systemd-run" "${systemd}/bin/systemd-run" \
      --replace-fail "/usr/bin/systemd-tmpfiles" "${systemd}/bin/systemd-tmpfiles"
    install -Dm644 contrib/ctron.tmpfiles.conf $out/lib/tmpfiles.d/ctron.conf

    # the remaining contrib files, as reference
    install -Dm644 -t $out/share/doc/ctron/contrib \
      contrib/sudoers.ctron.example \
      contrib/ctron-startup.service \
      contrib/ctron-resume@.service
  '';

  meta = {
    description = "Lightweight ASUS laptop control center (fullscreen TUI + headless CLI)";
    homepage = "https://github.com/kerempkl/ctron";
    license = lib.licenses.mit;
    platforms = lib.platforms.linux;
    mainProgram = "ctron";
  };
})
