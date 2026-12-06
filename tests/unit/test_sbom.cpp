/**
 * @file test_sbom.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx sbom` (roadmap 37): purls, components and the exact documents.
 */
#include "test.hpp"

#include "cx/commands/sbom.hpp"
#include "cx/formats/json.hpp"

#include <string>
#include <string_view>
#include <vector>

using namespace cx;

namespace {

ResolvedPackage package(std::string name, Dependency::Kind kind, std::optional<std::string> version,
                        std::optional<std::string> license) {
    ResolvedPackage p;
    p.name = name;
    p.declaration.name = std::move(name);
    p.declaration.kind = kind;
    if (version) {
        auto parsed = Version::parse(*version);
        p.version = parsed ? std::optional{*parsed} : std::nullopt;
    }
    p.license = std::move(license);
    return p;
}

/// app 1.0.0 -> fmt (registry), zlib (GitHub), local (path) -> fmt, openssl (system); doctest (dev).
Resolution fixture() {
    Resolution res;
    res.root.name = "app";
    res.root.version = "1.0.0";
    res.root.license = "MIT";
    res.root_dependencies = {"fmt", "local", "openssl", "zlib"};
    res.root_dev_dependencies = {"doctest"};
    auto fmt = package("fmt", Dependency::Kind::Registry, "11.1.4", "MIT");
    auto zlib = package("zlib", Dependency::Kind::Git, "1.3.1", "Zlib");
    zlib.declaration.git.url = "https://github.com/Madler/Zlib.git";
    zlib.commit = "0123456789abcdef0123456789abcdef01234567";
    auto local = package("local", Dependency::Kind::Path, "0.2.0", std::nullopt);
    local.dependencies = {"fmt"};
    auto openssl = package("openssl", Dependency::Kind::System, std::nullopt, std::nullopt);
    openssl.declaration.system.package = "OpenSSL";
    openssl.kind = ResolvedPackage::Kind::System;
    auto doctest = package("doctest", Dependency::Kind::Registry, "2.4.11", "MIT");
    doctest.dev_only = true;
    res.packages = {fmt, zlib, local, openssl, doctest};
    res.lockfile.packages = {
        {.name = "doctest",
         .version = "2.4.11",
         .source = "registry+https://reg.example/index",
         .checksum = "sha256:dd"},
        {.name = "fmt", .version = "11.1.4", .source = "registry+https://reg.example/index", .checksum = "sha256:ab"},
        {.name = "local", .version = "0.2.0", .source = "path+../local", .dependencies = {"fmt"}},
        {.name = "zlib",
         .version = "1.3.1",
         .source = "git+https://github.com/Madler/Zlib.git?tag=v1.3.1",
         .commit = "0123456789abcdef0123456789abcdef01234567"},
    };
    return res;
}

constexpr std::string_view kCycloneDx = R"json({
  "bomFormat": "CycloneDX",
  "specVersion": "1.6",
  "serialNumber": "urn:uuid:5816009e-3b86-8ffe-8a71-1c32aa5ef8ab",
  "version": 1,
  "metadata": {
    "timestamp": "2023-11-14T22:13:20Z",
    "tools": {
      "components": [
        {
          "type": "application",
          "name": "cx",
          "version": "1.2.0"
        }
      ]
    },
    "component": {
      "type": "application",
      "bom-ref": "app",
      "name": "app",
      "version": "1.0.0",
      "licenses": [
        {
          "expression": "MIT"
        }
      ],
      "purl": "pkg:generic/app@1.0.0"
    }
  },
  "components": [
    {
      "type": "library",
      "bom-ref": "fmt",
      "name": "fmt",
      "version": "11.1.4",
      "scope": "required",
      "licenses": [
        {
          "expression": "MIT"
        }
      ],
      "hashes": [
        {
          "alg": "SHA-256",
          "content": "ab"
        }
      ],
      "purl": "pkg:generic/fmt@11.1.4?checksum=sha256:ab&repository_url=https://reg.example/index",
      "properties": [
        {
          "name": "cx:origin",
          "value": "registry"
        },
        {
          "name": "cx:source",
          "value": "registry+https://reg.example/index"
        }
      ]
    },
    {
      "type": "library",
      "bom-ref": "openssl",
      "name": "openssl",
      "scope": "required",
      "purl": "pkg:generic/OpenSSL",
      "properties": [
        {
          "name": "cx:origin",
          "value": "system"
        },
        {
          "name": "cx:provided-by",
          "value": "environment"
        }
      ]
    }
  ],
  "dependencies": [
    {
      "ref": "app",
      "dependsOn": [
        "fmt",
        "openssl"
      ]
    },
    {
      "ref": "fmt",
      "dependsOn": []
    },
    {
      "ref": "openssl",
      "dependsOn": []
    }
  ],
  "vulnerabilities": [
    {
      "bom-ref": "CX-1/fmt",
      "id": "CX-1",
      "description": "Overflow",
      "detail": "affected: <11.2; patched: >=11.2",
      "advisories": [
        {
          "url": "https://adv.example/1"
        }
      ],
      "affects": [
        {
          "ref": "fmt"
        }
      ]
    }
  ]
}
)json";

constexpr std::string_view kSpdx = R"json({
  "spdxVersion": "SPDX-2.3",
  "dataLicense": "CC0-1.0",
  "SPDXID": "SPDXRef-DOCUMENT",
  "name": "app-1.0.0",
  "documentNamespace": "https://spdx.org/spdxdocs/app-1.0.0-5816009e-3b86-8ffe-8a71-1c32aa5ef8ab",
  "creationInfo": {
    "created": "1970-01-01T00:00:00Z",
    "creators": [
      "Tool: cx-1.2.0"
    ]
  },
  "packages": [
    {
      "name": "app",
      "SPDXID": "SPDXRef-Package-app",
      "versionInfo": "1.0.0",
      "downloadLocation": "NOASSERTION",
      "filesAnalyzed": false,
      "licenseConcluded": "NOASSERTION",
      "licenseDeclared": "MIT",
      "copyrightText": "NOASSERTION",
      "externalRefs": [
        {
          "referenceCategory": "PACKAGE-MANAGER",
          "referenceType": "purl",
          "referenceLocator": "pkg:generic/app@1.0.0"
        }
      ]
    },
    {
      "name": "fmt",
      "SPDXID": "SPDXRef-Package-fmt",
      "versionInfo": "11.1.4",
      "downloadLocation": "NOASSERTION",
      "filesAnalyzed": false,
      "licenseConcluded": "NOASSERTION",
      "licenseDeclared": "MIT",
      "copyrightText": "NOASSERTION",
      "checksums": [
        {
          "algorithm": "SHA256",
          "checksumValue": "ab"
        }
      ],
      "externalRefs": [
        {
          "referenceCategory": "PACKAGE-MANAGER",
          "referenceType": "purl",
          "referenceLocator": "pkg:generic/fmt@11.1.4?checksum=sha256:ab&repository_url=https://reg.example/index"
        }
      ]
    },
    {
      "name": "openssl",
      "SPDXID": "SPDXRef-Package-openssl",
      "downloadLocation": "NOASSERTION",
      "filesAnalyzed": false,
      "licenseConcluded": "NOASSERTION",
      "licenseDeclared": "NOASSERTION",
      "copyrightText": "NOASSERTION",
      "externalRefs": [
        {
          "referenceCategory": "PACKAGE-MANAGER",
          "referenceType": "purl",
          "referenceLocator": "pkg:generic/OpenSSL"
        }
      ],
      "comment": "Found with find_package(): provided by the environment, so cx can't know its version"
    }
  ],
  "relationships": [
    {
      "spdxElementId": "SPDXRef-DOCUMENT",
      "relationshipType": "DESCRIBES",
      "relatedSpdxElement": "SPDXRef-Package-app"
    },
    {
      "spdxElementId": "SPDXRef-Package-app",
      "relationshipType": "DEPENDS_ON",
      "relatedSpdxElement": "SPDXRef-Package-fmt"
    },
    {
      "spdxElementId": "SPDXRef-Package-app",
      "relationshipType": "DEPENDS_ON",
      "relatedSpdxElement": "SPDXRef-Package-openssl"
    }
  ]
}
)json";

} // namespace

TEST_CASE("sbom: package URLs for each source") {
    const auto res = fixture();
    CHECK_EQ(sbom::purl(*res.find("fmt"), res.lockfile.find("fmt")),
             "pkg:generic/fmt@11.1.4?checksum=sha256:ab&repository_url=https://reg.example/index");
    CHECK_EQ(sbom::purl(*res.find("zlib"), res.lockfile.find("zlib")),
             "pkg:github/madler/zlib@0123456789abcdef0123456789abcdef01234567");
    CHECK_EQ(sbom::purl(*res.find("local"), res.lockfile.find("local")), "pkg:generic/local@0.2.0");
    CHECK_EQ(sbom::purl(*res.find("openssl"), nullptr), "pkg:generic/OpenSSL");
    auto other = *res.find("zlib");
    other.declaration.git.url = "https://git.example/zlib";
    CHECK_EQ(
        sbom::purl(other, nullptr),
        "pkg:generic/zlib@1.3.1?vcs_url=git%2Bhttps://git.example/zlib%400123456789abcdef0123456789abcdef01234567");
}

TEST_CASE("sbom: components, scopes and license warnings") {
    const auto res = fixture();
    const auto normal = sbom::components(res, false);
    REQUIRE(normal.size() == 4u);
    CHECK_EQ(normal[0].name, "fmt");
    CHECK_EQ(normal[0].sha256, std::optional<std::string>{"ab"});
    CHECK(normal[2].from_environment); // openssl
    CHECK(!normal[2].version);
    const auto all = sbom::components(res, true);
    REQUIRE(all.size() == 5u);
    CHECK(all[0].name == "doctest" && all[0].scope == sbom::Scope::Dev);
    const auto warnings = sbom::license_warnings(normal);
    REQUIRE(warnings.size() == 1u);
    CHECK(warnings[0].starts_with("`local` has no license"));
    CHECK_ERR(sbom::parse_format("xml"));
    CHECK_ERR(sbom::generate(res, {.format = sbom::Format::Spdx,
                                   .tool_version = "1.2.0",
                                   .vulnerabilities = {{.id = "X", .package = "fmt", .title = "t"}}}));
}

TEST_CASE("sbom: CycloneDX and SPDX documents (exact text)") {
    auto res = fixture();
    // Keep the documents short: fmt and openssl only.
    res.root_dependencies = {"fmt", "openssl"};
    res.root_dev_dependencies = {};
    std::erase_if(res.packages, [](const ResolvedPackage& p) { return p.name != "fmt" && p.name != "openssl"; });
    const auto cyclonedx = sbom::generate(res, {.format = sbom::Format::CycloneDx,
                                                .epoch = 1700000000,
                                                .tool_version = "1.2.0",
                                                .vulnerabilities = {{.id = "CX-1",
                                                                     .package = "fmt",
                                                                     .title = "Overflow",
                                                                     .url = "https://adv.example/1",
                                                                     .affected = "<11.2",
                                                                     .patched = ">=11.2"}}});
    REQUIRE_OK(cyclonedx);
    CHECK_OK(json::parse(*cyclonedx));
    CHECK_EQ(*cyclonedx, kCycloneDx);
    const auto spdx = sbom::generate(res, {.format = sbom::Format::Spdx, .tool_version = "1.2.0"});
    REQUIRE_OK(spdx);
    CHECK_OK(json::parse(*spdx));
    CHECK_EQ(*spdx, kSpdx);
    // The same lockfile gives the same document.
    CHECK_EQ(*sbom::generate(res, {.format = sbom::Format::Spdx, .tool_version = "1.2.0"}), *spdx);
}
