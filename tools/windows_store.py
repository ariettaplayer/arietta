#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the package for the Microsoft Store (MSIX) of a folder that tools/windows_package.py made.

    python3 -I tools/windows_store.py FOLDER OUT --makemsix DIR [--name NAME --publisher "CN=..." --publisher-name NAME --display-name NAME]

FOLDER is copied to OUT.folder with the manifest and the pictures Windows wants beside the
programs, and packed into OUT (a .msix) with Microsoft's own packer (github.com/microsoft/msix-packaging,
built with -DMSIX_PACK=on: DIR has its bin/ and lib/), which checks the manifest. The package is not signed: the Store signs what it
takes. NAME, "CN=..." and the publisher's name are those Partner Center gives under "Product identity"; without them
stand-ins are used, for trying the package only:

    Windows with "Developer Mode" on (Settings, System, For developers), in PowerShell, in OUT.folder:
        Add-AppxPackage -Register AppxManifest.xml

The Store takes no version that begins with 0, and wants 0 as the fourth number: 1.0.0 is 1.0.0.0 there. A package of
a version before that, for trying it only, is 1.6.4.0 for 0.6.4: nothing of the kind may ever be submitted, since the
Store and Windows take it for newer than 1.0.0 (such a trial is removed before 1.0.0 is installed).
"""
import argparse
import os
import shutil
import subprocess
import sys
from xml.sax.saxutils import quoteattr

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import windows_installer  # noqa: E402

HERE = windows_installer.HERE
ICON = os.path.join(HERE, 'branding', 'icons', 'hicolor', 'scalable', 'apps', 'arietta.svg')
NIGHT = '#131316'
# (name, width, height, the mark's size): the mark in the middle of the night, or alone.
PICTURES = [('StoreLogo', 50, 50, 50), ('StoreLogo.scale-200', 100, 100, 100), ('StoreLogo.scale-400', 200, 200, 200),
            ('Square44x44Logo', 44, 44, 44), ('Square44x44Logo.scale-200', 88, 88, 88),
            ('Square150x150Logo', 150, 150, 100), ('Square150x150Logo.scale-200', 300, 300, 200)]


def store_version(version):
    first, second, third = (int(n) for n in version.split('.'))
    return f'{max(first, 1)}.{second}.{third}.0'


def manifest(name, publisher, publisher_name, display_name):
    kinds = ''.join(f'\n              <uap:FileType>.{k.lower().lstrip(".")}</uap:FileType>' for k in windows_installer.kinds())
    return f'''<?xml version="1.0" encoding="utf-8"?>
<Package xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10"
         xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10"
         xmlns:uap3="http://schemas.microsoft.com/appx/manifest/uap/windows10/3"
         xmlns:desktop="http://schemas.microsoft.com/appx/manifest/desktop/windows10"
         xmlns:rescap="http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities"
         IgnorableNamespaces="uap uap3 desktop rescap">
  <Identity Name={quoteattr(name)} Publisher={quoteattr(publisher)} Version="{store_version(windows_installer.version())}" ProcessorArchitecture="x64"/>
  <Properties>
    <DisplayName>{display_name}</DisplayName>
    <PublisherDisplayName>{publisher_name}</PublisherDisplayName>
    <Logo>Store\\StoreLogo.png</Logo>
  </Properties>
  <Dependencies>
    <TargetDeviceFamily Name="Windows.Desktop" MinVersion="10.0.18362.0" MaxVersionTested="10.0.26100.0"/>
  </Dependencies>
  <Resources>
    <Resource Language="en-us"/>
    <Resource Language="de"/>
    <Resource Language="hr"/>
  </Resources>
  <Applications>
    <Application Id="Arietta" Executable="arietta.exe" EntryPoint="Windows.FullTrustApplication">
      <uap:VisualElements DisplayName="{display_name}" Description="Plays music from MP3 to hi-res and DSD" BackgroundColor="{NIGHT}"
                          Square150x150Logo="Store\\Square150x150Logo.png" Square44x44Logo="Store\\Square44x44Logo.png"/>
      <Extensions>
        <uap3:Extension Category="windows.fileTypeAssociation">
          <uap3:FileTypeAssociation Name="music" MultiSelectModel="Player" Parameters="--together &quot;%1&quot;">
            <uap:DisplayName>Music</uap:DisplayName>
            <uap:SupportedFileTypes>{kinds}
            </uap:SupportedFileTypes>
          </uap3:FileTypeAssociation>
        </uap3:Extension>
        <uap3:Extension Category="windows.appExecutionAlias" Executable="arietta.exe" EntryPoint="Windows.FullTrustApplication">
          <uap3:AppExecutionAlias>
            <desktop:ExecutionAlias Alias="arietta.exe"/>
          </uap3:AppExecutionAlias>
        </uap3:Extension>
      </Extensions>
    </Application>
  </Applications>
  <Capabilities>
    <rescap:Capability Name="runFullTrust"/>
  </Capabilities>
</Package>
'''


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('folder')
    a.add_argument('out')
    a.add_argument('--makemsix', required=True, metavar='DIR')
    a.add_argument('--name', default='Arietta.Trial')
    a.add_argument('--publisher', default='CN=Arietta-Trial')
    a.add_argument('--publisher-name', default='Arietta (trial)')
    a.add_argument('--display-name', default='Arietta', help='the name reserved in Partner Center')
    o = a.parse_args()
    out, tree = os.path.abspath(o.out), os.path.abspath(o.out) + '.folder'
    if not os.path.isfile(os.path.join(o.folder, 'arietta.exe')):
        sys.exit(f'{o.folder}: no arietta.exe (make the folder with tools/windows_package.py)')
    for there in (out, tree):
        if os.path.exists(there):
            sys.exit(f'{there} is there already')
    shutil.copytree(o.folder, tree)
    os.makedirs(os.path.join(tree, 'Store'))
    for name, width, height, mark in PICTURES:
        where = os.path.join(tree, 'Store', name + '.png')
        subprocess.run(['rsvg-convert', '--page-width', str(width), '--page-height', str(height), '--left', str((width - mark) // 2),
                        '--top', str((height - mark) // 2), '-w', str(mark), '-h', str(mark), '-o', where, ICON], check=True)
    # The licences of what is in it ask for the scripts that make it: this one, beside the others in the sources.
    shutil.copy2(os.path.abspath(__file__), os.path.join(tree, 'source'))
    with open(os.path.join(tree, 'AppxManifest.xml'), 'w', encoding='utf-8', newline='\r\n') as f:
        f.write(manifest(o.name, o.publisher, o.publisher_name, o.display_name))
    env = dict(os.environ, LD_LIBRARY_PATH=os.path.join(o.makemsix, 'lib'))
    subprocess.run([os.path.join(o.makemsix, 'bin', 'makemsix'), 'pack', '-d', tree, '-p', out], check=True, env=env)
    print(f'{out}: {os.path.getsize(out) / 1048576:.1f} MiB, version {store_version(windows_installer.version())}')


if __name__ == '__main__':
    main()
