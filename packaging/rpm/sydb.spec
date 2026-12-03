%global debug_package %{nil}

Name:           sydb
Version:        0.2.0
Release:        1%{?dist}
Summary:        adb-like control of a Symbian phone (host CLI)
License:        MIT
URL:            https://github.com/resymbian/sydb
Source0:        sydb.py
Source1:        SKILL.md
Source2:        README.md
Source3:        LICENSE
BuildArch:      noarch
Requires:       python3

%description
sydb talks to sydbd.exe on a Nokia/Symbian phone over Wi-Fi or a serial
socket. It lists, pulls and pushes files with CRC-32 verification, captures
the screen as BMP and injects key presses. Authentication is a shared token
with an HMAC-SHA256 challenge/response.

This package contains the Python host CLI and the bundled AI-agent skill
(sydb skill).

%prep

%build

%install
install -d %{buildroot}%{_bindir}
install -m 0755 %{SOURCE0} %{buildroot}%{_bindir}/sydb
install -Dm644 %{SOURCE1} %{buildroot}%{_datadir}/sydb/skill/SKILL.md
install -Dm644 %{SOURCE2} %{buildroot}%{_docdir}/sydb/README.md
install -Dm644 %{SOURCE3} %{buildroot}%{_licensedir}/sydb/LICENSE

%files
%{_bindir}/sydb
%{_datadir}/sydb/skill/SKILL.md
%{_docdir}/sydb/README.md
%{_licensedir}/sydb/LICENSE

%changelog
* Thu Dec 03 2026 resymbian <github@inled.es> - 0.2.0-1
- Require an on-phone Yes/No dialog before every connection.

* Thu Dec 03 2026 resymbian <github@inled.es> - 0.1.0-1
- First package: host CLI with token authentication and the agent skill.
