#include <StormLib.h>
#include <SimpleOpt.h>
#include <iostream>
#include <string>
#include <vector>
#include <algorithm>
#include <stdlib.h>
#include <stdio.h>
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
    OPT_DEST,
    OPT_FULLPATH,
    OPT_LOWERCASE,
    OPT_MAXSIZE,
    OPT_MAXTOTAL,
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
    { OPT_DEST,             "-o",               SO_REQ_SEP },
    { OPT_DEST,             "--dest",           SO_REQ_SEP },
    { OPT_FULLPATH,         "-f",               SO_NONE    },
    { OPT_FULLPATH,         "--fullpath",       SO_NONE    },
    { OPT_LOWERCASE,        "-c",               SO_NONE    },
    { OPT_LOWERCASE,        "--lowercase",      SO_NONE    },
    { OPT_MAXSIZE,          "--max-size",       SO_REQ_SEP },
    { OPT_MAXTOTAL,         "--max-total",      SO_REQ_SEP },
    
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
         << "    -e <PATTERN>:            Same as --search, but the found files are also extracted" << endl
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

// The declared (uncompressed) size of an archive entry, found the same way
// extractFileAnyLocale() finds the entry: neutral locale first, then each
// locale the name actually has. Returns false if the entry can't be opened.
static bool getFileSizeAnyLocale(HANDLE hArchive, const char* szName, unsigned long long* pSize)
{
    HANDLE hFile = NULL;
    if (!SFileOpenFileEx(hArchive, szName, SFILE_OPEN_FROM_MPQ, &hFile))
    {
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

    DWORD dwHigh = 0;
    DWORD dwLow = SFileGetFileSize(hFile, &dwHigh);
    SFileCloseFile(hFile);
    if (dwLow == SFILE_INVALID_SIZE)
        return false;

    *pSize = ((unsigned long long) dwHigh << 32) | dwLow;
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
    bool bExtraction = false;
    bool bUseFullPath = false;
    bool bLowerCase = false;
    // Limits guard against archives whose tables declare bogus entries: map
    // protectors pad the hash/block tables with tens of thousands of fake
    // entries claiming up to the size of the whole archive, which "extract"
    // into junk and can fill a disk when extracting by wildcard.
    unsigned long long ullMaxSize = 0;   // 0 = unlimited
    unsigned long long ullMaxTotal = 0;  // 0 = unlimited


    // Parse the command-line parameters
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
                    break;

                case OPT_EXTRACT:
                    strSearchPattern = args.OptionArg();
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

    
    // Search the files
    if (!strSearchPattern.empty())
    {
        if ((strSearchPattern.find("*") == string::npos) && (strSearchPattern.find("?") == string::npos))
        {
            // An exact name is extracted whatever it declares, so the limits are
            // checked here too: an entry can declare gigabytes that compress
            // to a few megabytes. Only the one file would be written, so
            // --max-total caps it like --max-size.
            unsigned long long ullLimit = ullMaxSize;
            if (ullMaxTotal && (!ullLimit || ullMaxTotal < ullLimit))
                ullLimit = ullMaxTotal;

            unsigned long long ullSize = 0;
            if (ullLimit && bExtraction
                && getFileSizeAnyLocale(hArchive, strSearchPattern.c_str(), &ullSize)
                && ullSize > ullLimit)
            {
                cerr << "Refusing oversized file: " << strSearchPattern << " (" << ullSize
                     << " bytes, limit " << ullLimit << ")" << endl;
                SFileCloseArchive(hArchive);
                return -1;
            }

            tSearchResult r;
            r.strFullPath = strSearchPattern;

            searchResults.push_back(r);
        }
        else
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
                    if (ullMaxSize && findData.dwFileSize > ullMaxSize)
                    {
                        ++ulSkipped;
                        continue;
                    }

                    cout << "  - " << findData.cFileName << endl;

                    tSearchResult r;
                    r.strFullPath = findData.cFileName;

                    searchResults.push_back(r);
                } while (SFileFindNextFile(handle, &findData));

                SFileFindClose(handle);

                if (ulSkipped)
                    cerr << "Skipped " << ulSkipped << " file(s) larger than --max-size" << endl;
            }
            else
            {
                cout << "No file found!" << endl;
            }
        }
    }

    // Extraction
    if (bExtraction && !searchResults.empty())
    {
        cout << endl;
        cout << "Extracting files..." << endl;
        cout << endl;

        if (strDestination.at(strDestination.size() - 1) != '/')
            strDestination += "/";

        unsigned long long ullWritten = 0;

        vector<tSearchResult>::iterator iter, iterEnd;
        for (iter = searchResults.begin(), iterEnd = searchResults.end(); iter != iterEnd; ++iter)
        {
            if (ullMaxTotal && ullWritten >= ullMaxTotal)
            {
                cerr << "Stopped after writing " << ullWritten << " bytes: --max-total reached, "
                     << (iterEnd - iter) << " file(s) not extracted" << endl;
                break;
            }

            // The entry is written at a path made from its name that stays
            // inside --dest (safeOutputPath); it is still looked up by its
            // own name.
            string strOutPath = safeOutputPath(iter->strFullPath);
            if (strOutPath.empty())
            {
                cerr << "Skipping unsafe file name: " << iter->strFullPath << endl;
                continue;
            }

            if (!bUseFullPath)
                strOutPath = strOutPath.substr(strOutPath.find_last_of('/') + 1);

            if (bLowerCase)
                transform(strOutPath.begin(), strOutPath.end(), strOutPath.begin(), ::tolower);

            string strDestName = strDestination + strOutPath;

            if (bUseFullPath)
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

            if (!extractFileAnyLocale(hArchive, iter->strFullPath.c_str(), strDestName.c_str()))
            {
                cerr << "Failed to extract the file '" << iter->strFullPath << "' in " << strDestName << endl;
            }
            else if (ullMaxTotal)
            {
                struct stat st;
                if (stat(strDestName.c_str(), &st) == 0)
                    ullWritten += st.st_size;
            }
        }
    }

    SFileCloseArchive(hArchive);

    return 0;
}
