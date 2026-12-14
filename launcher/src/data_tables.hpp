#pragma once

// Where the launcher downloads Falcon's data tables from, and the SHA-256 the zip must have. Written by tools/make_data_tables.ps1 when a release is made (it zips the tables, takes their
// hash and puts it here); the launcher refuses a zip that does not match.
//
// This is still 26.3's set. 26.4's has to be exported from a 26.4 install first (tools/make_data_tables.ps1 -From <folder> -Version 26.4 -Tag <release>), which rewrites this file;
// until then the launcher carries the version in the zip's name and GameFiles::installTables refuses to install a zip named for another version, so the 26.3 tables can never end up
// being read as 26.4's (their block and item ids differ).
namespace launcher {

inline constexpr const char* kDataTablesUrl = "https://github.com/itarqos5/Falcon/releases/download/v1.2.0/falcon-data-26.3.zip";
inline constexpr const char* kDataTablesSha256 = "e32757140d4974aa622a0505c5db377d2244685cc202f3fe1de5cad5e9e91309";
inline constexpr unsigned long long kDataTablesSize = 2438730;

}  // namespace launcher
