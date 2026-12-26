Name:           feterm
Version:        0.7.2
Release:        1%{?dist}
Summary:        Modern terminal emulator with network-device syntax highlighting
License:        MIT
URL:            https://faheeme.gitlab.io/feterm-site/
Source0:        https://gitlab.com/faheeme/feterm/-/archive/v%{version}/%{name}-v%{version}.tar.gz

BuildRequires:  gcc make pkgconf-pkg-config
BuildRequires:  pkgconfig(sdl3) pkgconfig(libpcre2-8) pkgconfig(freetype2)
BuildRequires:  pkgconfig(fontconfig) pkgconfig(glesv2)
BuildRequires:  libasan libubsan desktop-file-utils
Requires:       hicolor-icon-theme
Recommends:     openssh-clients xdg-utils libnotify

%description
FEterm is a GPU-rendered terminal emulator for Wayland and X11 with tabs,
split panes, themes, inline images, an SSH/Telnet/serial session manager,
an SFTP file explorer, and PCRE2 syntax highlighting for Cisco, Arista and
Juniper output.

%prep
%autosetup -n %{name}-v%{version}

%build
%make_build PREFIX=%{_prefix} WERROR=

%install
%make_install PREFIX=%{_prefix}
# Check FEterm's COPR repo hourly, so "dnf upgrade" sees new releases without --refresh.
install -Dpm 0644 packaging/rpm/50-feterm.repo %{buildroot}%{_sysconfdir}/dnf/repos.override.d/50-feterm.repo

%check
make PREFIX=%{_prefix} WERROR= test
desktop-file-validate %{buildroot}%{_datadir}/applications/io.gitlab.faheeme.%{name}.desktop

%files
%license LICENSE
%doc README.md
%{_bindir}/%{name}
%{_mandir}/man1/%{name}.1*
%{_datadir}/%{name}/
%{_datadir}/applications/io.gitlab.faheeme.%{name}.desktop
%{_datadir}/icons/hicolor/*/apps/io.gitlab.faheeme.%{name}*
%dir %{_sysconfdir}/dnf/repos.override.d
%config(noreplace) %{_sysconfdir}/dnf/repos.override.d/50-feterm.repo

%changelog
* Sat Dec 26 2026 Faheem Essack <faheem.essack@gmail.com> - 0.7.2-1
- The name is now spelled FEterm (was FeTerm), with new icons; the small
  sizes show "FE>_". TERM_PROGRAM is now FEterm.

* Mon Dec 21 2026 Faheem Essack <faheem.essack@gmail.com> - 0.7.1-1
- Split all tabs into one grid of panes, and Revert to tabs
- Connect with FeLogin in split right / split down

* Thu Dec 10 2026 Faheem Essack <faheem.essack@gmail.com> - 0.7.0-1
- FeLogin: optional automatic SSH/Telnet login and enable from a private
  RANCID-style .feloginrc (off by default)

* Thu Dec 03 2026 Faheem Essack <faheem.essack@gmail.com> - 0.6.1-1
- Fix a test that read an uninitialised dialog (failed Ubuntu builds of 0.6.0)

* Thu Dec 03 2026 Faheem Essack <faheem.essack@gmail.com> - 0.6.0-1
- Ocean highlight colours with light-theme variants; addresses after a BGP
  status letter highlight; Snippets sidebar tab; paste and text selection
  in sidebar dialogs

* Wed Dec 02 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.9-1
- Move and swap panes, pane menu; per-session fixed width; Reconnect from
  the tab and pane menus; zoom only the focused pane, Ctrl+0 resets

* Thu Nov 26 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.8-1
- Connect in split down from the session menu; closing the window asks
  first while remote sessions are connected; title "FeTerm | <session>"

* Thu Nov 19 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.7-1
- Tab right-click menu, double-click rename and drag to reorder; anti-idle
  sends a space and a backspace, fixing ^M on Arista EOS and FortiOS

* Wed Nov 11 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.6-1
- Files tab: Home and Follow terminal folder work over ssh; check the
  COPR repo for updates hourly (dnf5)

* Mon Nov 09 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.5-1
- Vendor / OS logos with connection status on saved sessions; mouse_paste
  option; numpad first-press fix; Windows selections reach the clipboard

* Wed Nov 04 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.4-1
- Clone sessions into a new tab or split; Absinthe theme

* Tue Nov 03 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.3-1
- Draggable scrollbar, SSH agent forwarding option, two green themes

* Tue Oct 27 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.2-1
- macOS port; pty made non-blocking before fork; shortcut hints follow the keymap

* Tue Oct 27 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.1-1
- Security release: harden against malicious servers and hostile terminal output

* Tue Oct 27 2026 Faheem Essack <faheem.essack@gmail.com> - 0.5.0-1
- New upstream release: Windows port; Linux behaviour unchanged

* Mon Oct 26 2026 Faheem Essack <faheem.essack@gmail.com> - 0.4.3-1
- New upstream release: zooming no longer resizes the sidebar

* Fri Oct 23 2026 Faheem Essack <faheem.essack@gmail.com> - 0.4.2-1
- New upstream release: builds on aarch64

* Fri Oct 23 2026 Faheem Essack <faheem.essack@gmail.com> - 0.4.1-1
- Initial package
