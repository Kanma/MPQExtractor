#include <StormLib.h>
#include <SimpleOpt.h>
#include <iostream>
#include <string>
#include <vector>
#include <algorithm>
#include <set>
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
    string strFileName;
    string strFullPath;
};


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
    { OPT_DEST,             "-o",               SO_REQ_SEP },
    { OPT_DEST,             "--dest",           SO_REQ_SEP },
    { OPT_FULLPATH,         "-f",               SO_NONE    },
    { OPT_FULLPATH,         "--fullpath",       SO_NONE    },
    { OPT_LOWERCASE,        "-c",               SO_NONE    },
    { OPT_LOWERCASE,        "--lowercase",      SO_NONE    },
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
         << "    --report <FILE>          During extraction, write one line per matched file to FILE:" << endl
         << "                             <status> TAB <name in the archive> TAB <path written," << endl
         << "                             relative to --dest, '/'-separated; empty if none>." << endl
         << "                             Status is 'written', 'renamed' (another file of this run" << endl
         << "                             already took the path, so it went to 'name (2).ext' etc.)" << endl
         << "                             or 'failed' (with the path of the partial file it left, if" << endl
         << "                             any). Backslash, tab, CR and newline in a field are" << endl
         << "                             written as \\\\, \\t, \\r and \\n" << endl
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
         << endl;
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
    string strReportFile;
    FILE* pReport = NULL;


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

    
    // Search the files
    if (!strSearchPattern.empty())
    {
        if ((strSearchPattern.find("*") == string::npos) && (strSearchPattern.find("?") == string::npos))
        {
            tSearchResult r;
            r.strFileName = strSearchPattern.substr(strSearchPattern.find_last_of("\\") + 1);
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
                cout << endl;
                cout << "Found files:" << endl;

                do {
                    cout << "  - " << findData.cFileName << endl;

                    tSearchResult r;
                    r.strFileName = findData.szPlainName;
                    r.strFullPath = findData.cFileName;

                    searchResults.push_back(r);
                } while (SFileFindNextFile(handle, &findData));

                SFileFindClose(handle);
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

        // Output paths (relative to --dest) written so far in this run. Two
        // entries can map to one path (the same plain name in two folders
        // without --fullpath, names that differ only in case with
        // --lowercase); the later one is written next to it instead of over
        // it (uniqueOutputPath).
        set<string> writtenPaths;

        vector<tSearchResult>::iterator iter, iterEnd;
        for (iter = searchResults.begin(), iterEnd = searchResults.end(); iter != iterEnd; ++iter)
        {
            string strOutPath;

            if (bUseFullPath)
            {
                strOutPath = iter->strFullPath;
                replace(strOutPath.begin(), strOutPath.end(), '\\', '/');
            }
            else
            {
                strOutPath = iter->strFileName;
            }

            if (bLowerCase)
                transform(strOutPath.begin(), strOutPath.end(), strOutPath.begin(), ::tolower);

            const char* szStatus = "written";
            if (writtenPaths.find(outputPathKey(strOutPath)) != writtenPaths.end())
            {
                strOutPath = uniqueOutputPath(strOutPath, writtenPaths);
                szStatus = "renamed";
            }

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

            struct stat st;
            bool bExisted = (stat(strDestName.c_str(), &st) == 0);

            if (!extractFileAnyLocale(hArchive, iter->strFullPath.c_str(), strDestName.c_str()))
            {
                cerr << "Failed to extract the file '" << iter->strFullPath << "' in " << strDestName << endl;

                // Storm creates the file before reading the entry, so a read
                // that fails can leave a partial (often empty) file behind. It
                // is kept as before, reported with the entry, and not written
                // over by a later entry.
                if (!bExisted && stat(strDestName.c_str(), &st) == 0)
                {
                    writtenPaths.insert(outputPathKey(strOutPath));
                    writeReportLine(pReport, "failed", iter->strFullPath, strOutPath);
                }
                else
                {
                    writeReportLine(pReport, "failed", iter->strFullPath, "");
                }
                continue;
            }

            writtenPaths.insert(outputPathKey(strOutPath));
            writeReportLine(pReport, szStatus, iter->strFullPath, strOutPath);
        }
    }

    SFileCloseArchive(hArchive);

    if (pReport && fclose(pReport) != 0)
        cerr << "Failed to write the report file '" << strReportFile << "'" << endl;

    return 0;
}
