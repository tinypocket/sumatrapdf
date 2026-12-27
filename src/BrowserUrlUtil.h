/* Copyright 2024 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

enum class FileType : u8;

bool TouchBrowserUrlFileType(Str url, FileType* ftOut, Str* extOut);
bool TouchBrowserFileTypeIsDownloadableDoc(FileType ft);
FileType TouchBrowserFileTypeFromContentType(Str contentType);
TempStr TouchBrowserExtForFileType(FileType ft);
TempStr TbChipLabel(Str url);
// guessedHost: set when the result is an address made up from typed text
// with no scheme ("example.com" -> https://example.com), so a host that turns
// out not to exist can fall back to searching for the text
TempStr TouchBrowserAddressToUrlTemp(Str address, bool* guessedHost = nullptr);
TempStr TouchBrowserSearchUrlTemp(Str text);
// what the address bar's suggestions match on and show: the address without
// its scheme, "www.", "#fragment" and closing slash
TempStr TouchBrowserAddressKeyTemp(Str url);
// a search engine's result page: not a site anyone wants suggested again
bool TouchBrowserIsSearchResult(Str url);
// how well a favorite or visited page fits what was typed: 0 best .. 3, or -1
// when some typed word is in neither the title nor the address
int TouchBrowserSuggestRank(Str typed, Str title, Str url);
