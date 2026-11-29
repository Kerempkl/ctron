# NixOS module: programs.ctron
#
#   inputs.ctron.url = "github:kerempkl/ctron";
#   modules = [ inputs.ctron.nixosModules.default
#               { programs.ctron = { enable = true; users = [ "alice" ]; }; } ];
#
# What it sets up is contrib/ translated to NixOS, where /etc/udev,
# /etc/tmpfiles.d, /etc/sudoers.d and /usr/local cannot be written by hand:
# the group, group-write on the sysfs nodes ctron writes (SECURITY.md 4.6),
# and the narrow sudo rules for the two things that stay root-only
# (SECURITY.md 4.2/4.3). With these, ctron needs no blanket
# `wheelNeedsPassword = false`.
self:
{ config, lib, pkgs, ... }:

let
  cfg = config.programs.ctron;
  inherit (lib) mkEnableOption mkIf mkOption types;

  # contrib/ctron.tmpfiles.conf is the one list of nodes; only its `z`
  # lines are rules, and only the group can differ.
  tmpfilesRules = map
    (builtins.replaceStrings [ " root ctron " ] [ " root ${cfg.group} " ])
    (lib.filter (lib.hasPrefix "z ")
      (lib.splitString "\n" (builtins.readFile ../contrib/ctron.tmpfiles.conf)));

  # contrib/99-ctron.rules names its tools by FHS path (udev searches no
  # PATH); NixOS checks at build time that every RUN+= program exists.
  udevRules = builtins.replaceStrings
    [
      "/usr/bin/find"
      "/usr/bin/chgrp"
      "/usr/bin/chmod"
      "/usr/bin/systemd-run"
      "/usr/bin/systemd-tmpfiles"
      ''ENV{CTRON_GROUP}="ctron"''
    ]
    [
      "${pkgs.findutils}/bin/find"
      "${pkgs.coreutils}/bin/chgrp"
      "${pkgs.coreutils}/bin/chmod"
      "${config.systemd.package}/bin/systemd-run"
      "${config.systemd.package}/bin/systemd-tmpfiles"
      ''ENV{CTRON_GROUP}="${cfg.group}"''
    ]
    (builtins.readFile ../contrib/99-ctron.rules);

  # ctron runs its helpers through PATH (timeout, sudo, tee, asusctl,
  # busctl, nvidia-smi, hyprctl). A unit's default PATH has neither the
  # setuid wrappers nor the system profile.
  unitPath = [ "/run/wrappers" "/run/current-system/sw" ];

  sleepTargets = [
    "suspend.target"
    "hibernate.target"
    "hybrid-sleep.target"
    "suspend-then-hibernate.target"
  ];
in
{
  options.programs.ctron = {
    enable = mkEnableOption "ctron, the ASUS laptop control center";

    package = mkOption {
      type = types.package;
      default = self.packages.${pkgs.stdenv.hostPlatform.system}.ctron;
      defaultText = lib.literalExpression "ctron.packages.\${system}.ctron";
      description = "The ctron package to install.";
    };

    group = mkOption {
      type = types.str;
      default = "ctron";
      description = ''
        Group that gets write access to the sysfs nodes ctron writes
        (fan curves, platform profile, CPU ceilings and EPP, legacy PPT
        nodes, panel overdrive, NVIDIA boost/temperature, charge limit).
      '';
    };

    users = mkOption {
      type = types.listOf types.str;
      default = [ ];
      example = [ "alice" ];
      description = ''
        Users added to {option}`programs.ctron.group`. A new membership
        applies at the next login.
      '';
    };

    sysfsAccess = mkOption {
      type = types.bool;
      default = true;
      description = ''
        Install the tmpfiles lines and the udev rule that give the group
        write access to the sysfs nodes (contrib/ctron.tmpfiles.conf and
        contrib/99-ctron.rules). Without it every write falls back to
        `sudo -n tee`.
      '';
    };

    sudoRules = mkOption {
      type = types.bool;
      default = true;
      description = ''
        Let the group run, without a password, the two commands that need
        root and are not sysfs writes: the `ctron-ppt` wrapper (validated
        SMU watt and Tctl limits) and `nvidia-smi -lgc` / `-rgc` (the GPU
        core-clock lock).
      '';
    };

    ryzenSmu.enable = mkEnableOption ''
      the out-of-tree ryzen_smu kernel module (per-core temperature, power
      and voltage telemetry and native SMU limit writes, on the CPU
      families ctron knows)'';

    applyOnLogin = {
      enable = mkEnableOption ''
        a user unit that runs `ctron --apply-startup` (the Boot snapshot
        chosen in Preferences) when the session starts'';
      wantedBy = mkOption {
        type = types.listOf types.str;
        default = [ "graphical-session.target" ];
        description = ''
          Target that pulls the unit in. Hyprland without UWSM never
          reaches `graphical-session.target`; there, leave this option
          off and put `exec-once = ctron --apply-startup` in
          hyprland.conf instead (the compositor's environment is needed
          for a snapshot that sets the refresh rate).
        '';
      };
    };

    applyOnResume.users = mkOption {
      type = types.listOf types.str;
      default = [ ];
      example = [ "alice" ];
      description = ''
        Users whose Boot snapshot is applied again after suspend or
        hibernate (SMU limits, CPU ceilings and the GPU clock lock can
        reset there). It runs without a compositor, so a snapshot that
        sets `hz` should leave that row out.
      '';
    };
  };

  config = mkIf cfg.enable {
    environment.systemPackages = [ cfg.package ];

    users.groups.${cfg.group}.members = cfg.users;

    systemd.tmpfiles.rules = mkIf cfg.sysfsAccess tmpfilesRules;
    services.udev.extraRules = mkIf cfg.sysfsAccess udevRules;

    hardware.cpu.amd.ryzen-smu.enable = mkIf cfg.ryzenSmu.enable true;

    security.sudo.extraRules = mkIf cfg.sudoRules [
      {
        groups = [ cfg.group ];
        runAs = "root";   # the module default is ALL:ALL
        commands = [
          { command = "${cfg.package}/libexec/ctron-ppt"; options = [ "NOPASSWD" ]; }
          # ctron resolves nvidia-smi through PATH before handing it to sudo
          { command = "/run/current-system/sw/bin/nvidia-smi -lgc *"; options = [ "NOPASSWD" ]; }
          { command = "/run/current-system/sw/bin/nvidia-smi -rgc"; options = [ "NOPASSWD" ]; }
        ];
      }
    ];

    systemd.user.services.ctron-startup = mkIf cfg.applyOnLogin.enable {
      description = "Apply configured ctron boot snapshot";
      after = cfg.applyOnLogin.wantedBy;
      wantedBy = cfg.applyOnLogin.wantedBy;
      path = unitPath;
      serviceConfig = {
        Type = "oneshot";
        ExecStart = "${cfg.package}/bin/ctron --apply-startup";
      };
    };

    systemd.services = lib.listToAttrs (map
      (user: lib.nameValuePair "ctron-resume-${user}" {
        description = "Re-apply configured ctron boot snapshot after resume (${user})";
        after = sleepTargets;
        wantedBy = sleepTargets;
        path = unitPath;
        serviceConfig = {
          Type = "oneshot";
          User = user;
          ExecStart = "${cfg.package}/bin/ctron --apply-startup";
        };
      })
      cfg.applyOnResume.users);
  };
}
