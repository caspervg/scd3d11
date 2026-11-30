#!/usr/bin/env python3
"""Writes CycloneDX 1.6 and SPDX 2.3 SBOMs for SCD3D11.dll.

SBOM scanners only understand package managers, so they cannot see this project's vendored
sources. The components are therefore declared here; keep DEPENDENCIES in sync with vendor/.
The C++ runtime is linked in statically, so the toolset's parts of it are declared too, at the
versions in the build environment that vcvars sets up.
Both formats are written directly: the CycloneDX CLI's SPDX conversion drops the main package
and relationships and produces invalid SPDX identifiers. CI validates both files.

Usage: generate_sbom.py VERSION DLL_PATH OUTPUT_DIRECTORY
"""

import hashlib
import json
import os
import subprocess
import sys
import uuid
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def git(*args):
    return subprocess.run(["git", *args], cwd=ROOT, check=True, capture_output=True, text=True).stdout.strip()


def remote_tag(url, commit):
    # Submodules are checked out shallow in CI, so look the tag up on the remote instead of locally.
    for line in git("ls-remote", "--tags", url).splitlines():
        sha, ref = line.split()
        if sha == commit:
            return ref.removeprefix("refs/tags/").removesuffix("^{}")
    return None


# Licenses without an SPDX identifier, by the LicenseRef the SPDX document gives them: name, URL and
# the summary that stands in for their text.
PROPRIETARY_LICENSES = {
    "LicenseRef-Microsoft-Visual-Studio": (
        "Microsoft Visual Studio license terms", "https://visualstudio.microsoft.com/license-terms/",
        "Proprietary. The distributable code terms allow shipping it as part of a program built with it."),
    "LicenseRef-Microsoft-Windows-SDK": (
        "Microsoft Windows SDK license terms", "https://developer.microsoft.com/windows/downloads/windows-sdk/",
        "Proprietary. The distributable code terms allow shipping it as part of a program built with it."),
}


def runtime_packages():
    # The parts of the C++ runtime /MT links in: the standard library, vcruntime and the universal C runtime.
    toolset = os.environ.get("VCToolsVersion", "")
    ucrt = os.environ.get("UCRTVersion", "")

    def package(name, version, description, license, purl_name, **reference):
        return {
            "spdx_id": f"SPDXRef-{name}",
            "name": name,
            "version": version,
            "description": description,
            "license": license,
            "purl": f"pkg:generic/microsoft/{purl_name}" + (f"@{version}" if version else ""),
            "download_location": "NOASSERTION",
            **reference,
        }

    return [
        package("msvc-stl", toolset, "Microsoft C++ standard library, linked in statically from the MSVC toolset",
                "Apache-2.0 WITH LLVM-exception", "msvc-stl", vcs="https://github.com/microsoft/STL"),
        package("vcruntime", toolset, "Microsoft Visual C++ runtime, linked in statically from the MSVC toolset",
                "LicenseRef-Microsoft-Visual-Studio", "vcruntime",
                website="https://learn.microsoft.com/cpp/c-runtime-library/crt-library-features"),
        package("ucrt", ucrt, "Universal C Runtime, linked in statically from the Windows SDK",
                "LicenseRef-Microsoft-Windows-SDK", "ucrt",
                website="https://learn.microsoft.com/cpp/windows/universal-crt-deployment"),
    ]


def cyclonedx_component(package):
    component = {"type": "library", "bom-ref": package["purl"], "name": package["name"]}
    if package.get("version"):
        component["version"] = package["version"]
    component["description"] = package["description"]
    if package.get("sha256"):
        component["hashes"] = [{"alg": "SHA-256", "content": package["sha256"]}]
    if package["license"] in PROPRIETARY_LICENSES:
        name, url, _ = PROPRIETARY_LICENSES[package["license"]]
        component["licenses"] = [{"license": {"name": name, "url": url}}]
    elif " " in package["license"]:
        component["licenses"] = [{"expression": package["license"]}]
    else:
        component["licenses"] = [{"license": {"id": package["license"]}}]
    component["purl"] = package["purl"]
    component["externalReferences"] = [
        {"type": "vcs", "url": package["vcs"]} if package.get("vcs") else {"type": "website", "url": package["website"]}
    ]
    return component


def spdx_package(package):
    result = {"SPDXID": package["spdx_id"], "name": package["name"]}
    if package.get("version"):
        result["versionInfo"] = package["version"]
    result["description"] = package["description"]
    result["downloadLocation"] = package["download_location"]
    result["filesAnalyzed"] = False
    if package.get("sha256"):
        result["checksums"] = [{"algorithm": "SHA256", "checksumValue": package["sha256"]}]
    result["licenseConcluded"] = "NOASSERTION"
    result["licenseDeclared"] = package["license"]
    result["copyrightText"] = "NOASSERTION"
    result["primaryPackagePurpose"] = "LIBRARY"
    result["externalRefs"] = [
        {"referenceCategory": "PACKAGE-MANAGER", "referenceType": "purl", "referenceLocator": package["purl"]}
    ]
    return result


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    version = sys.argv[1].removeprefix("v")
    dll_path = Path(sys.argv[2])
    output_directory = Path(sys.argv[3])

    repository = os.environ.get("GITHUB_REPOSITORY", "caspervg/scd3d11")
    # The attested build hands the commit time in SOURCE_DATE_EPOCH, so rebuilding a commit writes
    # the same SBOM. Unset (local runs) keeps the current time and a random serial.
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch:
        timestamp = datetime.fromtimestamp(int(epoch), timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        serial = uuid.uuid5(uuid.NAMESPACE_URL, f"https://github.com/{repository}/sbom/{version}/{timestamp}")
    else:
        timestamp = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        serial = uuid.uuid4()

    def submodule(name, path, repository, license, description):
        url = f"https://github.com/{repository}"
        commit = git("-C", path, "rev-parse", "HEAD")
        revision = remote_tag(f"{url}.git", commit) or commit
        return {
            "spdx_id": f"SPDXRef-{name}",
            "name": name,
            "version": revision.removeprefix("v"),
            "description": f"{description}, commit {commit}",
            "license": license,
            "purl": f"pkg:github/{repository}@{revision}",
            "vcs": url,
            "download_location": f"git+{url}.git@{commit}",
        }

    main_package = {
        "spdx_id": "SPDXRef-SCD3D11",
        "name": "SCD3D11",
        "version": version,
        "description": "Direct3D 11 driver for SimCity 4",
        "license": "LGPL-2.1-or-later",
        "purl": f"pkg:github/{repository}@v{version}",
        "vcs": f"https://github.com/{repository}",
        "download_location": f"git+https://github.com/{repository}.git@{git('rev-parse', 'HEAD')}",
        "sha256": hashlib.sha256(dll_path.read_bytes()).hexdigest(),
    }
    dependencies = [
        submodule("reshade", "vendor/reshade", "crosire/reshade", "BSD-3-Clause",
                  "ReShade add-on API headers (include/ only)"),
        submodule("xxhash", "vendor/xxhash", "Cyan4973/xxHash", "BSD-2-Clause", "xxHash (xxhash.h only)"),
        submodule("gzcom-dll", "vendor/gzcom-dll", "nsgomez/gzcom-dll", "LGPL-2.1-or-later",
                  "GZCOM DLL plugin SDK (gzcom-dll/)"),
        submodule("sc4-dll-utilities", "vendor/sc4-dll-utilities", "0xC0000054/sc4-dll-utilities",
                  "LGPL-2.1-or-later", "SimCity 4 DLL plugin utilities, without Logger.cpp"),
        submodule("wil", "vendor/wil", "microsoft/wil", "MIT", "Windows Implementation Library headers"),
        submodule("sc4-options-api", "vendor/sc4-options-api", "aspctt/sc4-options-api", "LGPL-2.1-or-later",
                  "SC4 Options API renderer contract headers (include/ only)"),
        *runtime_packages(),
    ]
    proprietary = sorted({package["license"] for package in dependencies} & PROPRIETARY_LICENSES.keys())

    cyclonedx = {
        "bomFormat": "CycloneDX",
        "specVersion": "1.6",
        "serialNumber": f"urn:uuid:{serial}",
        "version": 1,
        "metadata": {
            "timestamp": timestamp,
            "tools": {"components": [{"type": "application", "name": "generate_sbom.py"}]},
            "component": cyclonedx_component(main_package),
        },
        "components": [cyclonedx_component(package) for package in dependencies],
        "dependencies": [
            {"ref": main_package["purl"], "dependsOn": [package["purl"] for package in dependencies]},
            *({"ref": package["purl"], "dependsOn": []} for package in dependencies),
        ],
    }

    spdx = {
        "spdxVersion": "SPDX-2.3",
        "dataLicense": "CC0-1.0",
        "SPDXID": "SPDXRef-DOCUMENT",
        "name": f"SCD3D11-{version}",
        "documentNamespace": f"https://github.com/{repository}/sbom/SCD3D11-{version}-{serial}",
        "creationInfo": {"created": timestamp, "creators": ["Tool: generate_sbom.py"]},
        "packages": [spdx_package(package) for package in [main_package, *dependencies]],
        "hasExtractedLicensingInfos": [
            {"licenseId": license, "name": PROPRIETARY_LICENSES[license][0],
             "seeAlsos": [PROPRIETARY_LICENSES[license][1]], "extractedText": PROPRIETARY_LICENSES[license][2]}
            for license in proprietary
        ],
        "relationships": [
            {"spdxElementId": "SPDXRef-DOCUMENT", "relationshipType": "DESCRIBES",
             "relatedSpdxElement": main_package["spdx_id"]},
            *({"spdxElementId": main_package["spdx_id"], "relationshipType": "DEPENDS_ON",
               "relatedSpdxElement": package["spdx_id"]} for package in dependencies),
        ],
    }

    output_directory.mkdir(parents=True, exist_ok=True)
    (output_directory / "SCD3D11.cdx.json").write_text(json.dumps(cyclonedx, indent=2) + "\n", encoding="utf-8")
    (output_directory / "SCD3D11.spdx.json").write_text(json.dumps(spdx, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
