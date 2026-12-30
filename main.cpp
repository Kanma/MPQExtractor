#include <StormLib.h>
#include <SimpleOpt.h>
#include <iostream>
#include <fstream>
#include <string>
#include <vector>
#include <algorithm>
#include <set>
#include <map>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#ifdef WIN32
    #include <io.h>
    #include <direct.h>
    #define mkdir(dirname, acl) _mkdir(dirname)
#else
    #include <unistd.h>
#endif
#include <sys/stat.h>


using namespace std;


struct tSearchResult
{
    string strFullPath;
    bool bTooLarge;      // over --max-size: listed in the report, not extracted
    DWORD dwHashIndex;   // the hash-table entry it was found by (HASH_ENTRY_FREE if none)
    DWORD dwBlockIndex;  // the block holding its data (HASH_ENTRY_FREE for an exact name)
    DWORD dwFlags;       // the block's flags
};


// A name to extract by name (-e without '*' or '?', or a line of
// --extract-names), and where to write it: at target (relative to --dest)
// when one is given, else at the path made from the name as usual.
struct tRequest
{
    string name;
    string target;
    bool bHasTarget;
};


// Where an archive entry is written, relative to the destination folder.
// Entry names come from the archive itself (its hash table, its (listfile))
// or from list files built out of its contents, so a crafted archive can name
// an entry "..\..\x", "/x" or "c:\x" and, with --fullpath, have it written
// outside --dest. The name is split on '\' and '/'; a drive prefix (a first
// component like "c:"), empty components, "." and ".." are dropped, control
// characters become '_', and the rest is joined with '/'. An empty result
// means the name has nothing that can be written. Only the output path is
// changed: the entry is still looked up in the archive by its own name.
static string safeOutputPath(const string& name)
{
    string result;
    size_t start = 0;
    bool first = true;
    while (start <= name.size())
    {
        size_t end = name.find_first_of("/\\", start);
        if (end == string::npos)
            end = name.size();
        string component = name.substr(start, end - start);
        start = end + 1;

        char letter = (char) (component.empty() ? 0 : component[0] | 0x20);
        bool drive = first && component.size() == 2 && component[1] == ':'
                     && letter >= 'a' && letter <= 'z';
        first = false;
        if (drive || component.empty() || component == "." || component == "..")
            continue;

        for (string::iterator it = component.begin(); it != component.end(); ++it)
        {
            unsigned char c = (unsigned char) *it;
            if (c < 0x20 || c == 0x7f)
                *it = '_';
        }

        if (!result.empty())
            result += '/';
        result += component;
    }
    return result;
}


// The last component of an archive name, as Storm takes it: after the last
// '\' or '/'.
static string plainName(const string& name)
{
    size_t slash = name.find_last_of("/\\");
    return (slash == string::npos) ? name : name.substr(slash + 1);
}


// True when a name reads the same as the path it is written to: components
// separated by '\' or '/', none of them empty (no leading, trailing or
// doubled separator), "." or "..", no drive prefix ("c:") and no control
// character. It is the spelling the game itself looks up, so where several
// entries compete for one output path or share one block, an entry with
// such a name wins over the others whatever their order in the archive (a
// map can hold a decoy "\war3map.w3i" ahead of the real "war3map.w3i").
static bool isPlainName(const string& name)
{
    size_t start = 0;
    while (true)
    {
        size_t end = name.find_first_of("/\\", start);
        if (end == string::npos)
            end = name.size();
        string component = name.substr(start, end - start);

        char letter = (char) (component.empty() ? 0 : component[0] | 0x20);
        if (start == 0 && component.size() == 2 && component[1] == ':' && letter >= 'a' && letter <= 'z')
            return false;
        if (component.empty() || component == "." || component == "..")
            return false;
        for (string::const_iterator it = component.begin(); it != component.end(); ++it)
        {
            unsigned char c = (unsigned char) *it;
            if (c < 0x20 || c == 0x7f)
                return false;
        }

        if (end == name.size())
            return true;
        start = end + 1;
    }
}


// Entries whose data is the same: those that point at one block, which map
// protectors and some editors do. An encrypted block is decrypted with a key
// made from the plain name, so there the plain name must match too. Empty
// for an exact name given to -e, which is never grouped.
static string sameDataKey(const tSearchResult& r)
{
    if (r.dwBlockIndex == HASH_ENTRY_FREE)
        return "";
    string key = to_string(r.dwBlockIndex);
    if (r.dwFlags & MPQ_FILE_ENCRYPTED)
    {
        string plain = plainName(r.strFullPath);
        transform(plain.begin(), plain.end(), plain.begin(), ::toupper);
        key += "|" + plain;
    }
    return key;
}


// Storm keeps one name per block: the first one it learns for it, from the
// archive's (listfile) or --applylist. Its search returns each hash-table
// entry that points at a block under that one name. Where a block was found
// through several entries, each entry is given the name it really has, the
// first one in the archive's (listfile) or the --applylist file (and
// matching the search pattern) that leads to it. An entry no list names
// keeps the block's name.
static void nameEntriesSharingBlocks(HANDLE hArchive, const string& strApplyListFile,
                                     const string& strMask, vector<tSearchResult>& results)
{
    map<DWORD, unsigned long> found;
    for (vector<tSearchResult>::const_iterator it = results.begin(); it != results.end(); ++it)
        ++found[it->dwBlockIndex];

    map<DWORD, size_t> unnamed;  // hash-table entry -> result, for blocks found more than once
    for (size_t i = 0; i < results.size(); ++i)
    {
        if (results[i].dwHashIndex != HASH_ENTRY_FREE && found[results[i].dwBlockIndex] > 1)
            unnamed[results[i].dwHashIndex] = i;
    }
    if (unnamed.empty())
        return;

    vector<const char*> lists(1, (const char*) NULL);  // NULL: the archive's (listfile)
    if (!strApplyListFile.empty())
        lists.push_back(strApplyListFile.c_str());

    for (size_t l = 0; l < lists.size() && !unnamed.empty(); ++l)
    {
        SFILE_FIND_DATA listData;
        HANDLE hList = SListFileFindFirstFile(hArchive, lists[l], strMask.c_str(), &listData);
        if (!hList)
            continue;
        do {
            // Each locale of a name is its own hash-table entry.
            LCID locales[16];
            DWORD dwLocales = sizeof(locales) / sizeof(locales[0]);
            DWORD dwResult = SFileEnumLocales(hArchive, listData.cFileName, locales, &dwLocales, 0);
            if (dwResult != ERROR_SUCCESS && dwResult != ERROR_INSUFFICIENT_BUFFER)
                continue;
            if (dwLocales > sizeof(locales) / sizeof(locales[0]))
                dwLocales = sizeof(locales) / sizeof(locales[0]);

            for (DWORD i = 0; i < dwLocales; ++i)
            {
                HANDLE hFile = NULL;
                DWORD dwHashIndex = HASH_ENTRY_FREE;
                SFileSetLocale(locales[i]);
                if (SFileOpenFileEx(hArchive, listData.cFileName, SFILE_OPEN_FROM_MPQ, &hFile))
                {
                    if (!SFileGetFileInfo(hFile, SFileInfoHashIndex, &dwHashIndex, sizeof(dwHashIndex), NULL))
                        dwHashIndex = HASH_ENTRY_FREE;
                    SFileCloseFile(hFile);
                }
                SFileSetLocale(0);

                map<DWORD, size_t>::iterator it = unnamed.find(dwHashIndex);
                if (it != unnamed.end())
                {
                    results[it->second].strFullPath = listData.cFileName;
                    unnamed.erase(it);
                }
            }
        } while (!unnamed.empty() && SListFileFindNextFile(hList, &listData));
        SListFileFindClose(hList);
    }
}


// One entry to extract, and the entries with the same data that are not
// extracted again but reported as its duplicates.
struct tPlannedEntry
{
    size_t index;
    vector<size_t> duplicates;
};


// What a pattern extraction does, decided before anything is written. Of
// the entries with the same data (sameDataKey), one is extracted: the first
// with a plain name (isPlainName) in search order, or else the first that
// can be written (not over --max-size, something left of its name); the
// others, including names with nothing left, are its duplicates. Then the entries with a plain name are
// extracted before the others (each keeping search order), so that where
// several entries land on one output path, the plain name is the one
// written there and the others are renamed.
static vector<tPlannedEntry> planExtraction(const vector<tSearchResult>& results)
{
    map<string, size_t> chosen;  // sameDataKey -> the entry extracted for it
    for (size_t i = 0; i < results.size(); ++i)
    {
        string key = sameDataKey(results[i]);
        if (key.empty() || results[i].bTooLarge || safeOutputPath(results[i].strFullPath).empty())
            continue;
        map<string, size_t>::iterator it = chosen.find(key);
        if (it == chosen.end())
            chosen[key] = i;
        else if (!isPlainName(results[it->second].strFullPath) && isPlainName(results[i].strFullPath))
            it->second = i;
    }

    vector<tPlannedEntry> plan;
    map<size_t, size_t> planned;  // entry -> its place in plan
    for (size_t i = 0; i < results.size(); ++i)
    {
        map<string, size_t>::const_iterator it = chosen.find(sameDataKey(results[i]));
        if (it == chosen.end() || it->second == i)
        {
            planned[i] = plan.size();
            tPlannedEntry entry;
            entry.index = i;
            plan.push_back(entry);
        }
    }
    for (size_t i = 0; i < results.size(); ++i)
    {
        map<string, size_t>::const_iterator it = chosen.find(sameDataKey(results[i]));
        if (it != chosen.end() && it->second != i)
            plan[planned[it->second]].duplicates.push_back(i);
    }

    stable_partition(plan.begin(), plan.end(), [&results](const tPlannedEntry& entry) {
        return isPlainName(results[entry.index].strFullPath);
    });
    return plan;
}


// The key under which an output path (relative to --dest) is remembered, to
// notice two entries of one run being written to the same file. Windows and
// macOS file systems ignore case by default, so case is folded there.
static string outputPathKey(const string& path)
{
    string key = path;
#if defined(WIN32) || defined(__APPLE__)
    transform(key.begin(), key.end(), key.begin(), ::tolower);
#endif
    return key;
}


// A path next to "path" that no earlier entry of this run was written to:
// "dir/name (2).ext", "dir/name (3).ext", ... The extension is the part of the
// last component from its last '.', unless that '.' is the first character.
static string uniqueOutputPath(const string& path, const set<string>& written)
{
    size_t slash = path.find_last_of('/');
    size_t nameStart = (slash == string::npos) ? 0 : slash + 1;
    size_t dot = path.find_last_of('.');
    if (dot == string::npos || dot <= nameStart)
        dot = path.size();

    for (unsigned long n = 2; ; ++n)
    {
        string candidate = path.substr(0, dot) + " (" + to_string(n) + ")" + path.substr(dot);
        if (written.find(outputPathKey(candidate)) == written.end())
            return candidate;
    }
}


// One line of the --report file: "<status>\t<name>\t<path>\n". A backslash,
// tab, carriage return or newline inside a field is written as "\\", "\t",
// "\r" or "\n", so every line has exactly three fields. Other bytes are
// written as they are.
static void writeReportField(FILE* pReport, const string& field)
{
    for (string::const_iterator it = field.begin(); it != field.end(); ++it)
    {
        switch (*it)
        {
            case '\\': fputs("\\\\", pReport); break;
            case '\t': fputs("\\t", pReport); break;
            case '\r': fputs("\\r", pReport); break;
            case '\n': fputs("\\n", pReport); break;
            default:   fputc(*it, pReport); break;
        }
    }
}

static void writeReportLine(FILE* pReport, const char* szStatus, const string& name, const string& path)
{
    if (!pReport)
        return;
    fputs(szStatus, pReport);
    fputc('\t', pReport);
    writeReportField(pReport, name);
    fputc('\t', pReport);
    writeReportField(pReport, path);
    fputc('\n', pReport);
}


// Appends a Unicode code point to out, UTF-8 encoded.
static void appendUtf8(string& out, unsigned long cp)
{
    if (cp < 0x80)
        out += (char) cp;
    else if (cp < 0x800)
    {
        out += (char) (0xC0 | (cp >> 6));
        out += (char) (0x80 | (cp & 0x3F));
    }
    else if (cp < 0x10000)
    {
        out += (char) (0xE0 | (cp >> 12));
        out += (char) (0x80 | ((cp >> 6) & 0x3F));
        out += (char) (0x80 | (cp & 0x3F));
    }
    else
    {
        out += (char) (0xF0 | (cp >> 18));
        out += (char) (0x80 | ((cp >> 12) & 0x3F));
        out += (char) (0x80 | ((cp >> 6) & 0x3F));
        out += (char) (0x80 | (cp & 0x3F));
    }
}

static bool parseHex4(const string& s, size_t pos, unsigned long& value)
{
    if (pos + 4 > s.size())
        return false;
    value = 0;
    for (size_t i = pos; i < pos + 4; ++i)
    {
        char c = s[i];
        value <<= 4;
        if (c >= '0' && c <= '9')      value |= c - '0';
        else if (c >= 'a' && c <= 'f') value |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') value |= c - 'A' + 10;
        else return false;
    }
    return true;
}

// A JSON string starting at s[pos] (the opening quote). On success pos is
// just past the closing quote. Escapes, \uXXXX included (surrogate pairs
// too), are decoded to UTF-8; other bytes are kept as they are. A NUL
// (\u0000) is refused: no archive name can hold one.
static bool parseJsonString(const string& s, size_t& pos, string& out, string& error)
{
    out.clear();
    if (pos >= s.size() || s[pos] != '"')
    {
        error = "expected a string";
        return false;
    }
    ++pos;
    while (pos < s.size())
    {
        unsigned char c = (unsigned char) s[pos++];
        if (c == '"')
            return true;
        if (c < 0x20)
        {
            error = "control character in a string";
            return false;
        }
        if (c != '\\')
        {
            out += (char) c;
            continue;
        }
        if (pos >= s.size())
            break;
        char e = s[pos++];
        switch (e)
        {
            case '"':  out += '"'; break;
            case '\\': out += '\\'; break;
            case '/':  out += '/'; break;
            case 'b':  out += '\b'; break;
            case 'f':  out += '\f'; break;
            case 'n':  out += '\n'; break;
            case 'r':  out += '\r'; break;
            case 't':  out += '\t'; break;
            case 'u':
            {
                unsigned long cp;
                if (!parseHex4(s, pos, cp))
                {
                    error = "bad \\u escape";
                    return false;
                }
                pos += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF)
                {
                    unsigned long low;
                    if (pos + 6 > s.size() || s[pos] != '\\' || s[pos + 1] != 'u'
                        || !parseHex4(s, pos + 2, low) || low < 0xDC00 || low > 0xDFFF)
                    {
                        error = "unpaired surrogate in a \\u escape";
                        return false;
                    }
                    pos += 6;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                }
                else if (cp >= 0xDC00 && cp <= 0xDFFF)
                {
                    error = "unpaired surrogate in a \\u escape";
                    return false;
                }
                if (cp == 0)
                {
                    error = "NUL in a string";
                    return false;
                }
                appendUtf8(out, cp);
                break;
            }
            default:
                error = string("bad escape \\") + e;
                return false;
        }
    }
    error = "unterminated string";
    return false;
}

static void skipJsonSpace(const string& s, size_t& pos)
{
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n'))
        ++pos;
}

// One line of an --extract-names file: a JSON object with a "name" (a
// non-empty string) and an optional "target" (a string, or null for none).
// Any other key is refused, so that a misspelt key is not silently ignored.
static bool parseNamesLine(const string& line, tRequest& request, string& error)
{
    size_t pos = 0;
    bool bName = false, bTarget = false;
    request.name.clear();
    request.target.clear();
    request.bHasTarget = false;

    skipJsonSpace(line, pos);
    if (pos >= line.size() || line[pos] != '{')
    {
        error = "expected a JSON object";
        return false;
    }
    ++pos;
    skipJsonSpace(line, pos);
    if (pos < line.size() && line[pos] == '}')
        ++pos;
    else
    {
        while (true)
        {
            string key, value;
            skipJsonSpace(line, pos);
            if (!parseJsonString(line, pos, key, error))
                return false;
            skipJsonSpace(line, pos);
            if (pos >= line.size() || line[pos] != ':')
            {
                error = "expected ':' after \"" + key + "\"";
                return false;
            }
            ++pos;
            skipJsonSpace(line, pos);

            bool bNull = line.compare(pos, 4, "null") == 0;
            if (bNull)
                pos += 4;
            else if (!parseJsonString(line, pos, value, error))
            {
                error = "\"" + key + "\": " + error;
                return false;
            }

            if (key == "name")
            {
                if (bName)
                {
                    error = "\"name\" given twice";
                    return false;
                }
                if (bNull || value.empty())
                {
                    error = "\"name\" must be a non-empty string";
                    return false;
                }
                bName = true;
                request.name = value;
            }
            else if (key == "target")
            {
                if (bTarget)
                {
                    error = "\"target\" given twice";
                    return false;
                }
                bTarget = true;
                request.bHasTarget = !bNull;
                request.target = value;
            }
            else
            {
                error = "unknown key \"" + key + "\"";
                return false;
            }

            skipJsonSpace(line, pos);
            if (pos < line.size() && line[pos] == ',')
            {
                ++pos;
                continue;
            }
            if (pos < line.size() && line[pos] == '}')
            {
                ++pos;
                break;
            }
            error = "expected ',' or '}'";
            return false;
        }
    }
    skipJsonSpace(line, pos);
    if (pos != line.size())
    {
        error = "text after the object";
        return false;
    }
    if (!bName)
    {
        error = "no \"name\"";
        return false;
    }
    return true;
}

// Reads an --extract-names file ("-": standard input): JSON Lines, one
// object per line (parseNamesLine); blank lines are ignored. A malformed
// line stops the run before anything is extracted.
static bool loadNamesFile(const string& path, vector<tRequest>& requests)
{
    ifstream file;
    istream* in = &cin;
    if (path != "-")
    {
        file.open(path.c_str(), ios::in | ios::binary);
        if (!file)
        {
            cerr << "Failed to open the names file '" << path << "'" << endl;
            return false;
        }
        in = &file;
    }

    string line;
    unsigned long ulLine = 0;
    while (getline(*in, line))
    {
        ++ulLine;
        size_t pos = 0;
        skipJsonSpace(line, pos);
        if (pos == line.size())
            continue;

        tRequest request;
        string error;
        if (!parseNamesLine(line, request, error))
        {
            cerr << "--extract-names " << path << ", line " << ulLine << ": " << error << endl;
            return false;
        }
        requests.push_back(request);
    }
    if (in->bad())
    {
        cerr << "Failed to read the names file '" << path << "'" << endl;
        return false;
    }
    return true;
}


/**************************** COMMAND-LINE PARSING ****************************/

// The valid options
enum
{
    OPT_HELP,
    OPT_LISTFILE,
    OPT_APPLYLIST,
    OPT_PATCHPREFIX,
    OPT_PATCHES,
    OPT_SEARCH,
    OPT_EXTRACT,
    OPT_EXTRACTNAMES,
    OPT_DEST,
    OPT_FULLPATH,
    OPT_LOWERCASE,
    OPT_MAXSIZE,
    OPT_MAXTOTAL,
    OPT_REPORT,
};


const CSimpleOpt::SOption COMMAND_LINE_OPTIONS[] = {
    { OPT_HELP,             "-h",               SO_NONE    },
    { OPT_HELP,             "--help",           SO_NONE    },
    { OPT_APPLYLIST,         "-a",              SO_REQ_SEP },
    { OPT_APPLYLIST,         "--applylist",     SO_REQ_SEP },
    { OPT_LISTFILE,         "-l",               SO_REQ_SEP },
    { OPT_LISTFILE,         "--listfile",       SO_REQ_SEP },
    { OPT_PATCHPREFIX,      "--prefix",         SO_REQ_SEP },
    { OPT_PATCHES,          "-p",               SO_MULTI },
    { OPT_PATCHES,          "--patches",        SO_MULTI },
    { OPT_SEARCH,           "-s",               SO_REQ_SEP },
    { OPT_SEARCH,           "--search",         SO_REQ_SEP },
    { OPT_EXTRACT,          "-e",               SO_REQ_SEP },
    { OPT_EXTRACT,          "--extract",        SO_REQ_SEP },
    { OPT_EXTRACTNAMES,     "--extract-names",  SO_REQ_SEP },
    { OPT_DEST,             "-o",               SO_REQ_SEP },
    { OPT_DEST,             "--dest",           SO_REQ_SEP },
    { OPT_FULLPATH,         "-f",               SO_NONE    },
    { OPT_FULLPATH,         "--fullpath",       SO_NONE    },
    { OPT_LOWERCASE,        "-c",               SO_NONE    },
    { OPT_LOWERCASE,        "--lowercase",      SO_NONE    },
    { OPT_MAXSIZE,          "--max-size",       SO_REQ_SEP },
    { OPT_MAXTOTAL,         "--max-total",      SO_REQ_SEP },
    { OPT_REPORT,           "--report",         SO_REQ_SEP },
    
    SO_END_OF_OPTIONS
};


/********************************** FUNCTIONS *********************************/

void showUsage(const std::string& strApplicationName)
{
    cout << "MPQExtractor" << endl
         << "Usage: " << strApplicationName << " [options] <filename>" << endl
         << endl
         << "This program can either:" << endl
         << "  - retrieve the list of files in a MPQ archive" << endl
         << "  - search for the list of files corresponding to a given pattern in a MPQ archive" << endl
         << "  - extract some files from a MPQ archive" << endl
         << "  - apply some patches to a MPQ archive before extracting some files" << endl
         << "  - combine some of the above options" << endl
         << endl
         << "Options:" << endl
         << "    --help, -h:              Display this help" << endl
         << "    --applylist <FILE>" << endl
         << "    -a <FILE>                Apply list file FILE to the archive" << endl
         << "    --listfile <FILE>," << endl
         << "    -l <FILE>:               Retrieve the list of files in the archive and save it" << endl
         << "                             in FILE" << endl
         << "    --search <PATTERN>," << endl
         << "    -s <PATTERN>:            Search for the list of files corresponding to a PATTERN" << endl
         << "                             in the archive" << endl
         << "    --extract <PATTERN>," << endl
         << "    -e <PATTERN>:            Same as --search, but the found files are also extracted." << endl
         << "                             A name without * or ? is extracted by name; -e can then" << endl
         << "                             be given several times (a PATTERN can't be mixed with" << endl
         << "                             other names)" << endl
         << "    --extract-names <FILE>   Extract the names listed in FILE ('-': standard input)," << endl
         << "                             JSON Lines, one {\"name\": \"...\", \"target\": \"...\"} per" << endl
         << "                             line. 'target' (optional) is where to write it, relative" << endl
         << "                             to --dest; without it, the usual path. Can be combined" << endl
         << "                             with -e names" << endl
         << "    --dest <PATH>," << endl
         << "    -o <PATH>:               The folder where the files are extracted (default: the" << endl
         << "                             current one)" << endl
         << "    --fullpath, -f:          During extraction, preserve the path hierarchy found" << endl
         << "                             inside the archive" << endl
         << "    --patches <FILE-1> <FILE-2> ... <FILE-N>," << endl
         << "    -p <FILE-1> <FILE-2> ... <FILE-N>:" << endl
         << "                             The patches to apply to the archive before extracting files," << endl
         << "                             in their order of application. A per-patch prefix can be " << endl
         << "                             specified with a comma (e.g. -p wow-update-13164.MPQ,base)" << endl
         << "    --prefix <PREFIX>        Path prefix to apply to all patches which do not specify their " << endl
         << "                             own explicit prefix" << endl
         << "    --lowercase, -c:         Convert extracted file paths to lowercase" <<endl
         << "    --max-size <SIZE>        Ignore files matched by a search pattern whose declared" << endl
         << "                             (uncompressed) size exceeds SIZE. Accepts K, M and G" << endl
         << "                             suffixes (e.g. 64K). An exact name given to -e whose size" << endl
         << "                             exceeds SIZE is refused (nothing extracted, exit code 255)" << endl
         << "    --max-total <SIZE>       Stop extracting once SIZE bytes have been written in total" << endl
         << "                             (same suffixes as --max-size); also refuses an exact name" << endl
         << "                             larger than SIZE" << endl
         << "    --report <FILE>          During extraction, write one line per matched file to FILE:" << endl
         << "                             <status> TAB <name in the archive> TAB <path written," << endl
         << "                             relative to --dest, '/'-separated; empty if none>." << endl
         << "                             Status is 'written', 'renamed' (another file of this run" << endl
         << "                             already took the path, so it went to 'name (2).ext' etc.)," << endl
         << "                             'duplicate' (its data is a block already written in this" << endl
         << "                             run; the path is that file's)," << endl
         << "                             'skipped' (nothing of the name is left to write)," << endl
         << "                             for names: 'missing' (not in the archive) and 'unsafe'" << endl
         << "                             (nothing of the name or target is left to write)," << endl
         << "                             'too-large' (over --max-size or --max-total) or 'failed'" << endl
         << "                             (with the path of the partial file it left, if any)." << endl
         << "                             Backslash, tab, CR and newline in a field are written as" << endl
         << "                             \\\\, \\t, \\r and \\n" << endl
         << endl
         << "Examples:" << endl
         << endl
         << "  1) Retrieve the list of files in a MPQ archive:" << endl
         << endl
         << "       ./MPQExtractor -l list.txt archive.MPQ" << endl
         << endl
         << "  2) Search all the *.M2 files in a MPQ archive:" << endl
         << endl
         << "       ./MPQExtractor -s *.M2 archive.MPQ" << endl
         << endl
         << "  3) Extract a specific file from a MPQ archive:" << endl
         << "       IMPORTANT: The file name must be enclosed in \"\" to prevent the shell to" << endl
         << "                  interpret the \\ character as the start of an escape sequence." << endl
         << endl
         << "       ./MPQExtractor -e \"Path\\To\\The\\File\" -o out archive.MPQ" << endl
         << endl
         << "  4) Extract some specific files from a MPQ archive, preserving the path hierarchy" << endl
         << "     found inside the MPQ archive:" << endl
         << endl
         << "       ./MPQExtractor -e \"Path\\To\\Extract\\*\" -f -o out archive.MPQ" << endl
         << endl
         << "  5) Apply some patches before extracting a specific file from a MPQ archive:" << endl
         << endl
         << "       ./MPQExtractor -p patch-*.MPQ --prefix base -e \"Path\\To\\The\\File\" -o out archive.MPQ" << endl
         << endl
         << "  6) Extract everything and record where each file was written:" << endl
         << endl
         << "       ./MPQExtractor -e \"*\" -f -o out --report out.tsv archive.MPQ" << endl
         << endl
         << "  7) Extract a list of names, each to a path of its own:" << endl
         << endl
         << "       ./MPQExtractor --extract-names names.jsonl -o out --report out.tsv archive.MPQ" << endl
         << endl;
}

// Parse a byte count with an optional K, M or G (binary) suffix. Returns false
// on malformed input.
static bool parseSize(const char* szValue, unsigned long long* pSize)
{
    char* szEnd = NULL;
    unsigned long long size = strtoull(szValue, &szEnd, 10);
    if (szEnd == szValue)
        return false;

    switch (*szEnd)
    {
        case 'k': case 'K': size <<= 10; ++szEnd; break;
        case 'm': case 'M': size <<= 20; ++szEnd; break;
        case 'g': case 'G': size <<= 30; ++szEnd; break;
    }

    if (*szEnd != 0)
        return false;

    *pSize = size;
    return true;
}

bool isWar3Map(const std::string& filename) {
    // Find the position of the last dot in the filename
    size_t dotPosition = filename.rfind('.');
    if (dotPosition == std::string::npos) {
        // No dot found in the filename, so no extension
        return false;
    }

    // Extract the extension
    std::string extension = filename.substr(dotPosition);

    // Convert to lowercase for case-insensitive comparison
    std::transform(extension.begin(), extension.end(), extension.begin(), ::tolower);

    // Check if the extension matches .w3m or .w3x
    return extension == ".w3m" || extension == ".w3x";
}

// Some map protectors rewrite every hash-table entry to a non-neutral locale
// (and randomize the platform field) so that no file is reachable at the
// default neutral locale (0). SFileExtractFile then fails even though the file
// physically exists and the game loads it fine. When the default extraction
// fails, enumerate the locale(s) actually present for this name and retry under
// each one until it succeeds. Locale is a per-file property, so this is done
// per-file. The global locale is restored to neutral afterwards so unaffected
// files keep their normal behaviour.
static bool extractFileAnyLocale(HANDLE hArchive, const char* szName, const char* szDest)
{
    if (SFileExtractFile(hArchive, szName, szDest, SFILE_OPEN_FROM_MPQ))
        return true;

    LCID locales[16];
    DWORD dwMaxLocales = sizeof(locales) / sizeof(locales[0]);
    DWORD dwResult = SFileEnumLocales(hArchive, szName, locales, &dwMaxLocales, 0);
    if (dwResult != ERROR_SUCCESS && dwResult != ERROR_INSUFFICIENT_BUFFER)
        return false;
    if (dwMaxLocales > sizeof(locales) / sizeof(locales[0]))
        dwMaxLocales = sizeof(locales) / sizeof(locales[0]);

    for (DWORD i = 0; i < dwMaxLocales; ++i)
    {
        if (locales[i] == 0)
            continue; // neutral already tried above

        SFileSetLocale(locales[i]);
        bool bExtracted = SFileExtractFile(hArchive, szName, szDest, SFILE_OPEN_FROM_MPQ);
        SFileSetLocale(0); // restore neutral for subsequent files

        if (bExtracted)
            return true;
    }

    return false;
}

// An archive entry given by name, found the same way extractFileAnyLocale()
// finds it: neutral locale first, then each locale the name actually has.
// Its declared (uncompressed) size, and its block and flags, so that names
// that lead to one block can be written once (sameDataKey). Returns false
// if the entry can't be opened: the name is not in the archive.
static bool findFileAnyLocale(HANDLE hArchive, const char* szName, tSearchResult& entry, unsigned long long* pSize)
{
    HANDLE hFile = NULL;
    if (!SFileOpenFileEx(hArchive, szName, SFILE_OPEN_FROM_MPQ, &hFile))
    {
        hFile = NULL;
        LCID locales[16];
        DWORD dwMaxLocales = sizeof(locales) / sizeof(locales[0]);
        DWORD dwResult = SFileEnumLocales(hArchive, szName, locales, &dwMaxLocales, 0);
        if (dwResult != ERROR_SUCCESS && dwResult != ERROR_INSUFFICIENT_BUFFER)
            return false;
        if (dwMaxLocales > sizeof(locales) / sizeof(locales[0]))
            dwMaxLocales = sizeof(locales) / sizeof(locales[0]);

        for (DWORD i = 0; i < dwMaxLocales && hFile == NULL; ++i)
        {
            if (locales[i] == 0)
                continue;
            SFileSetLocale(locales[i]);
            if (!SFileOpenFileEx(hArchive, szName, SFILE_OPEN_FROM_MPQ, &hFile))
                hFile = NULL;
            SFileSetLocale(0);
        }
        if (hFile == NULL)
            return false;
    }

    entry.strFullPath = szName;
    entry.bTooLarge = false;
    if (!SFileGetFileInfo(hFile, SFileInfoHashIndex, &entry.dwHashIndex, sizeof(DWORD), NULL))
        entry.dwHashIndex = HASH_ENTRY_FREE;
    if (!SFileGetFileInfo(hFile, SFileInfoFileIndex, &entry.dwBlockIndex, sizeof(DWORD), NULL)
        || !SFileGetFileInfo(hFile, SFileInfoFlags, &entry.dwFlags, sizeof(DWORD), NULL))
    {
        entry.dwBlockIndex = HASH_ENTRY_FREE;  // not grouped with other names
        entry.dwFlags = 0;
    }

    DWORD dwHigh = 0;
    DWORD dwLow = SFileGetFileSize(hFile, &dwHigh);
    SFileCloseFile(hFile);
    *pSize = (dwLow == SFILE_INVALID_SIZE) ? 0 : (((unsigned long long) dwHigh << 32) | dwLow);
    return true;
}

int main(int argc, char** argv)
{
    HANDLE hArchive;
    string strApplyListFile;
    string strListFile;
    string strPatchPrefix;
    vector<string> patches;
    string strSearchPattern;
    string strDestination = ".";
    vector<tSearchResult> searchResults;
    vector<tRequest> requests;      // names to extract by name, in the order given
    bool bExtractPattern = false;   // -e with a pattern (strSearchPattern)
    bool bNamesFile = false;        // --extract-names given
    bool bSearchOption = false;     // -s given
    bool bExtraction = false;
    bool bUseFullPath = false;
    bool bLowerCase = false;
    string strReportFile;
    FILE* pReport = NULL;
    // Limits guard against archives whose tables declare bogus entries: map
    // protectors pad the hash/block tables with tens of thousands of fake
    // entries claiming up to the size of the whole archive, which "extract"
    // into junk and can fill a disk when extracting by wildcard.
    unsigned long long ullMaxSize = 0;   // 0 = unlimited
    unsigned long long ullMaxTotal = 0;  // 0 = unlimited


    // Parse the command-line parameters. SimpleOpt takes an argument that
    // starts with '-' for an option, so "--extract-names -" (standard input)
    // is passed to it as "--extract-names=-".
    static char szNamesFromStdin[] = "--extract-names=-";
    vector<char*> argvCopy;
    for (int i = 0; i < argc; ++i)
    {
        if (i + 1 < argc && !strcmp(argv[i], "--extract-names") && !strcmp(argv[i + 1], "-"))
        {
            argvCopy.push_back(szNamesFromStdin);
            ++i;
        }
        else
            argvCopy.push_back(argv[i]);
    }
    argvCopy.push_back(NULL);
    argc = (int) argvCopy.size() - 1;
    argv = &argvCopy[0];

    CSimpleOpt args(argc, argv, COMMAND_LINE_OPTIONS);
    while (args.Next())
    {
        if (args.LastError() == SO_SUCCESS)
        {
            switch (args.OptionId())
            {
                case OPT_HELP:
                    showUsage(argv[0]);
                    return 0;
                
                case OPT_APPLYLIST:
                    strApplyListFile = args.OptionArg();
                    break;
                
                case OPT_LISTFILE:
                    strListFile = args.OptionArg();
                    break;

                case OPT_PATCHPREFIX:
                    strPatchPrefix = args.OptionArg();
                    break;

                case OPT_PATCHES:
                {
                    unsigned int i = 1;
                    while (true)
                    {
                        char** val = args.MultiArg(i);
                        if (!val)
                            break;

                        patches.push_back(val[i - 1]);
                    }
                    break;
                }

                case OPT_SEARCH:
                    strSearchPattern = args.OptionArg();
                    bSearchOption = true;
                    break;

                case OPT_EXTRACT:
                {
                    // Each exact name is extracted by name, in the order
                    // given; a pattern is searched for. One pattern can't be
                    // mixed with other -e (checked below).
                    string arg = args.OptionArg();
                    if (arg.find_first_of("*?") != string::npos)
                    {
                        if (bExtractPattern)
                        {
                            cerr << "-e: only one pattern (with * or ?) can be extracted per run" << endl;
                            return -1;
                        }
                        strSearchPattern = arg;
                        bExtractPattern = true;
                    }
                    else
                    {
                        tRequest request;
                        request.name = arg;
                        request.bHasTarget = false;
                        requests.push_back(request);
                    }
                    bExtraction = true;
                    break;
                }

                case OPT_EXTRACTNAMES:
                    if (!loadNamesFile(args.OptionArg(), requests))
                        return -1;
                    bNamesFile = true;
                    bExtraction = true;
                    break;

                case OPT_DEST:
                    strDestination = args.OptionArg();
                    break;

                case OPT_FULLPATH:
                    bUseFullPath = true;
                    break;

                case OPT_LOWERCASE:
                    bLowerCase = true;
                    break;

                case OPT_MAXSIZE:
                    if (!parseSize(args.OptionArg(), &ullMaxSize))
                    {
                        cerr << "Invalid size for --max-size: " << args.OptionArg() << endl;
                        return -1;
                    }
                    break;

                case OPT_MAXTOTAL:
                    if (!parseSize(args.OptionArg(), &ullMaxTotal))
                    {
                        cerr << "Invalid size for --max-total: " << args.OptionArg() << endl;
                        return -1;
                    }
                    break;

                case OPT_REPORT:
                    strReportFile = args.OptionArg();
                    break;
            }
        }
        else
        {
            cerr << "Invalid argument: " << args.OptionText() << endl;
            return -1;
        }
    }

    if (args.FileCount() != 1)
    {
        cerr << "No MPQ file specified" << endl;
        return -1;
    }

    // A pattern extraction plans the whole set of matches together (shared
    // blocks, output paths); names are each extracted by name, in the order
    // given. Mixing the two in one run is refused rather than guessed at.
    if (bExtractPattern && (!requests.empty() || bNamesFile))
    {
        cerr << "-e with a pattern (* or ?) can't be combined with other -e names or --extract-names" << endl;
        return -1;
    }
    if (bSearchOption && bExtraction)
    {
        cerr << "--search can't be combined with --extract or --extract-names" << endl;
        return -1;
    }

    if (!strReportFile.empty())
    {
        if (!bExtraction)
        {
            cerr << "--report needs --extract" << endl;
            return -1;
        }

        pReport = fopen(strReportFile.c_str(), "wb");
        if (!pReport)
        {
            cerr << "Failed to open the report file '" << strReportFile << "'" << endl;
            return -1;
        }
    }

    
    cout << "Opening '" << args.File(0) << "'..." << endl;
    bool isMap = isWar3Map(args.File(0));
    if (!SFileOpenArchive(args.File(0), 0, MPQ_OPEN_READ_ONLY | (isMap ? MPQ_OPEN_FORCE_MPQ_V1 : 0) , &hArchive))
    {
        cerr << "Failed to open the file '" << args.File(0) << "'" << endl;
        return -1;
    }

    if (!strApplyListFile.empty())
    {
        if((SFileAddListFile(hArchive, strApplyListFile.c_str()))!= ERROR_SUCCESS)
        {
            cerr << "Failed to apply list file to archive" << endl;
            SFileCloseArchive(hArchive);
            return -1;
        }
    }

    // List file extraction
    if (!strListFile.empty())
    {
        if (!SFileExtractFile(hArchive, "(listfile)", strListFile.c_str(), SFILE_OPEN_FROM_MPQ))
        {
            cerr << "Failed to extract the list of files" << endl;
            SFileCloseArchive(hArchive);
            return -1;
        }
    }
    
    
    // Apply the patches
    if (!patches.empty())
    {
        vector<string>::iterator iter, iterEnd;

        string prefix;
        string patch;
        size_t idx;

        for (iter = patches.begin(), iterEnd = patches.end(); iter != iterEnd; ++iter)
        {
            prefix = strPatchPrefix;;
            patch = *iter;

            idx = patch.find_first_of(',');
            if (idx != string::npos)
            {
                prefix = patch.substr(idx+1, string::npos);
                patch = patch.substr(0, idx);
            }

            if (prefix.length())
            {
                cout << "Applying patch '" << patch << "' (prefix '" << prefix << "')..." << endl;
            }else{
                cout << "Applying patch '" << patch << "' (no prefix)..." << endl;
            }

            if (!SFileOpenPatchArchive(hArchive, patch.c_str(), prefix.c_str(), 0))
                cerr << "Failed to apply the patch '" << patch << "'" << endl;
        }
    }

    
    // Entries that point at one block are written once (sameDataKey). A block
    // index only means something within one archive, and with patches applied
    // an entry can come from any archive of the chain, so there every entry is
    // written on its own.
    const bool bShareBlocks = patches.empty();

    // Search the files
    if (!strSearchPattern.empty() && strSearchPattern.find_first_of("*?") != string::npos)
    {
        cout << endl;
        cout << "Searching for '" << strSearchPattern << "'..." << endl;

        SFILE_FIND_DATA findData;
        HANDLE handle = SFileFindFirstFile(hArchive, strSearchPattern.c_str(), &findData, 0);

        if (handle)
        {
            unsigned long ulSkipped = 0;

            cout << endl;
            cout << "Found files:" << endl;

            do {
                // Files over --max-size are left out of the list and not
                // extracted; they are kept only to be named in the report.
                tSearchResult r;
                r.strFullPath = findData.cFileName;
                r.bTooLarge = ullMaxSize && findData.dwFileSize > ullMaxSize;
                r.dwHashIndex = findData.dwHashIndex;
                r.dwBlockIndex = bShareBlocks ? findData.dwBlockIndex : HASH_ENTRY_FREE;
                r.dwFlags = findData.dwFileFlags;

                if (r.bTooLarge)
                    ++ulSkipped;
                else
                    cout << "  - " << findData.cFileName << endl;

                searchResults.push_back(r);
            } while (SFileFindNextFile(handle, &findData));

            SFileFindClose(handle);

            if (bExtraction && bShareBlocks)
                nameEntriesSharingBlocks(hArchive, strApplyListFile, strSearchPattern, searchResults);

            if (ulSkipped)
                cerr << "Skipped " << ulSkipped << " file(s) larger than --max-size" << endl;
        }
        else
        {
            cout << "No file found!" << endl;
        }
    }

    // Extraction
    if (bExtraction && (!searchResults.empty() || !requests.empty()))
    {
        cout << endl;
        cout << "Extracting files..." << endl;
        cout << endl;

        if (strDestination.at(strDestination.size() - 1) != '/')
            strDestination += "/";

        unsigned long long ullWritten = 0;
        bool bTotalReached = false;

        // Output paths (relative to --dest) written so far in this run. Two
        // entries can map to one path (the same plain name in two folders
        // without --fullpath, names that differ only in case with
        // --lowercase, names that are equal once made safe, two names given
        // one target); the one extracted later (planExtraction, or later in
        // the list of names) is written next to it instead of over it
        // (uniqueOutputPath).
        set<string> writtenPaths;

        // The path an entry is written at, relative to --dest: made from its
        // name so that it stays inside --dest (safeOutputPath; it is still
        // looked up by its own name), its last component without
        // --fullpath, lowercased with --lowercase. Empty if nothing of the
        // name is left.
        auto outputPathFor = [&](const string& name) -> string
        {
            string strOutPath = safeOutputPath(name);
            if (strOutPath.empty())
                return strOutPath;

            if (!bUseFullPath)
                strOutPath = strOutPath.substr(strOutPath.find_last_of('/') + 1);

            if (bLowerCase)
                transform(strOutPath.begin(), strOutPath.end(), strOutPath.begin(), ::tolower);
            return strOutPath;
        };

        // Extract the entry "name" at strOutPath (relative to --dest, made
        // safe): returns its status for the report, and sets strReportedPath
        // to the path to report with it ("" for none).
        auto writeEntry = [&](const string& name, string strOutPath, string& strReportedPath) -> const char*
        {
            strReportedPath.clear();

            const char* szStatus = "written";
            if (writtenPaths.find(outputPathKey(strOutPath)) != writtenPaths.end())
            {
                strOutPath = uniqueOutputPath(strOutPath, writtenPaths);
                szStatus = "renamed";
            }

            string strDestName = strDestination + strOutPath;

            // Folders are created with --fullpath (--dest itself included, as
            // before) and for a target in a folder.
            if (bUseFullPath || strOutPath.find('/') != string::npos)
            {
                size_t offset = strDestName.find_last_of("/");
                if (offset != string::npos)
                {
                    string dest = strDestName.substr(0, offset + 1);

                    size_t start = dest.find("/", 0);
                    while (start != string::npos)
                    {
                        string dirname = dest.substr(0, start);

                        DIR* d = opendir(dirname.c_str());
                        if (!d)
                            mkdir(dirname.c_str(), S_IRUSR | S_IWUSR | S_IXUSR | S_IRGRP | S_IXGRP | S_IROTH | S_IXOTH);
                        else
                            closedir(d);

                        start = dest.find("/", start + 1);
                    }
                }
            }

            struct stat st;
            bool bExisted = (stat(strDestName.c_str(), &st) == 0);

            if (!extractFileAnyLocale(hArchive, name.c_str(), strDestName.c_str()))
            {
                cerr << "Failed to extract the file '" << name << "' in " << strDestName << endl;

                // Storm creates the file before reading the entry, so a read
                // that fails can leave a partial (often empty) file behind. It
                // is kept as before, reported with the entry, and not written
                // over by a later entry.
                if (!bExisted && stat(strDestName.c_str(), &st) == 0)
                {
                    writtenPaths.insert(outputPathKey(strOutPath));
                    strReportedPath = strOutPath;
                }
                return "failed";
            }

            writtenPaths.insert(outputPathKey(strOutPath));
            strReportedPath = strOutPath;

            if (stat(strDestName.c_str(), &st) == 0)
                ullWritten += st.st_size;
            return szStatus;
        };

        vector<tPlannedEntry> plan = planExtraction(searchResults);
        for (vector<tPlannedEntry>::const_iterator planned = plan.begin(); planned != plan.end(); ++planned)
        {
            const tSearchResult& entry = searchResults[planned->index];

            // An entry over --max-size has no duplicates: entries with the
            // same data have the same size.
            if (entry.bTooLarge)
            {
                writeReportLine(pReport, "too-large", entry.strFullPath, "");
                continue;
            }

            if (!bTotalReached && ullMaxTotal && ullWritten >= ullMaxTotal)
            {
                bTotalReached = true;
                unsigned long ulLeft = 0;
                for (vector<tPlannedEntry>::const_iterator it = planned; it != plan.end(); ++it)
                    if (!searchResults[it->index].bTooLarge)
                        ulLeft += 1 + it->duplicates.size();
                cerr << "Stopped after writing " << ullWritten << " bytes: --max-total reached, "
                     << ulLeft << " file(s) not extracted" << endl;
            }

            string strPath;
            const char* szStatus = "too-large";
            if (!bTotalReached)
            {
                string strOutPath = outputPathFor(entry.strFullPath);
                if (strOutPath.empty())
                {
                    cerr << "Skipping unsafe file name: " << entry.strFullPath << endl;
                    szStatus = "skipped";
                }
                else
                    szStatus = writeEntry(entry.strFullPath, strOutPath, strPath);
            }
            writeReportLine(pReport, szStatus, entry.strFullPath, strPath);

            // The same data under other names is not written again: those
            // entries are its duplicates, or share its fate when it wasn't
            // written.
            bool bWritten = !strcmp(szStatus, "written") || !strcmp(szStatus, "renamed");
            for (size_t i = 0; i < planned->duplicates.size(); ++i)
                writeReportLine(pReport, bWritten ? "duplicate" : szStatus,
                                searchResults[planned->duplicates[i]].strFullPath, bWritten ? strPath : "");
        }

        // Names (-e without a pattern, --extract-names), one at a time in the
        // order given, each with one line in the report: 'missing' when the
        // archive has no such entry (the run goes on); 'duplicate' when its
        // block was already written in this run under an earlier name (not
        // written again; the path is that file's); 'unsafe' when nothing of
        // its target, or without one of its name, is left to write;
        // 'too-large' when it declares more than --max-size or more than is
        // left of --max-total; else 'written', 'renamed' or 'failed' as for a
        // pattern. A single -e name keeps its old behaviour on a limit: it is
        // refused with exit code 255.
        bool bSingleName = requests.size() == 1 && !bNamesFile;
        map<string, string> writtenBlocks;  // sameDataKey -> path written for it
        for (vector<tRequest>::const_iterator request = requests.begin(); request != requests.end(); ++request)
        {
            const string& name = request->name;

            tSearchResult entry;
            unsigned long long ullSize = 0;
            if (!findFileAnyLocale(hArchive, name.c_str(), entry, &ullSize))
            {
                cerr << "File not found: " << name << endl;
                writeReportLine(pReport, "missing", name, "");
                continue;
            }

            string key = bShareBlocks ? sameDataKey(entry) : "";
            map<string, string>::const_iterator written = key.empty() ? writtenBlocks.end() : writtenBlocks.find(key);
            if (written != writtenBlocks.end())
            {
                writeReportLine(pReport, "duplicate", name, written->second);
                continue;
            }

            string strOutPath = request->bHasTarget ? safeOutputPath(request->target) : outputPathFor(name);
            if (strOutPath.empty())
            {
                cerr << "Skipping unsafe file name: " << (request->bHasTarget ? request->target : name) << endl;
                writeReportLine(pReport, "unsafe", name, "");
                continue;
            }

            // An entry can declare gigabytes that compress to a few megabytes,
            // so the declared size is checked before anything is written.
            // Once --max-total is used up, nothing more is written.
            unsigned long long ullLeft = ullMaxTotal - min(ullWritten, ullMaxTotal);
            bool bOverSize = ullMaxSize && ullSize > ullMaxSize;
            bool bOverTotal = ullMaxTotal && (ullSize > ullLeft || ullLeft == 0);
            if (bOverSize || bOverTotal)
            {
                unsigned long long ullLimit = bOverSize ? ullMaxSize : ullLeft;
                if (bOverSize && bOverTotal)
                    ullLimit = min(ullMaxSize, ullLeft);
                cerr << "Refusing oversized file: " << name << " (" << ullSize
                     << " bytes, limit " << ullLimit << ")" << endl;
                writeReportLine(pReport, "too-large", name, "");
                if (bSingleName)
                {
                    if (pReport)
                        fclose(pReport);
                    SFileCloseArchive(hArchive);
                    return -1;
                }
                continue;
            }

            string strPath;
            const char* szStatus = writeEntry(name, strOutPath, strPath);
            writeReportLine(pReport, szStatus, name, strPath);
            if (!key.empty() && (!strcmp(szStatus, "written") || !strcmp(szStatus, "renamed")))
                writtenBlocks[key] = strPath;
        }
    }

    SFileCloseArchive(hArchive);

    if (pReport && fclose(pReport) != 0)
        cerr << "Failed to write the report file '" << strReportFile << "'" << endl;

    return 0;
}
