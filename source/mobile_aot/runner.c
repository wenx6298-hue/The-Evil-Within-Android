/* Executed from the APK native library directory, never from writable storage. */
#include <Python.h>
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>
int main(int argc, char **argv) {
    if (argc != 4 || argv[1][0]!='/' || argv[2][0]!='/' || argv[3][0]!='/') return 2;
    if (prctl(PR_SET_PDEATHSIG,SIGKILL) || getppid()==1 || chdir(argv[1])) return 3;
    umask(0077);
    setenv("LIBCAPSTONE_PATH",argv[2],1);
    setenv("TMPDIR",argv[1],1);
    PyConfig config;
    PyConfig_InitIsolatedConfig(&config);
    config.write_bytecode=0;
    config.buffered_stdio=0;
    config.site_import=0;
    config.module_search_paths_set=1;
    wchar_t *lib=Py_DecodeLocale("kit/stdlib",NULL);
    if(!lib || PyStatus_Exception(PyWideStringList_Append(&config.module_search_paths,lib))) return 4;
    PyMem_RawFree(lib);
    if(PyStatus_Exception(PyConfig_SetBytesArgv(&config,argc,argv))) return 5;
    PyStatus st=Py_InitializeFromConfig(&config);
    PyConfig_Clear(&config);
    if(PyStatus_Exception(st)) Py_ExitStatusException(st);
    int status=PyRun_SimpleString(
        "import sys,importlib.util,os\n"
        "class ExtensionFinder:\n"
        " @classmethod\n"
        " def find_spec(cls,name,path=None,target=None):\n"
        "  if '.' in name or not name.isidentifier():return None\n"
        "  dest=sys.argv[2]+'/libpy_'+name+'.so'\n"
        "  if os.path.isfile(dest):return importlib.util.spec_from_file_location(name,dest)\n"
        "sys.meta_path.insert(0,ExtensionFinder)\n"
        "sys.path.insert(0,os.path.abspath('kit/py'))\n"
        "import mobile\n"
        "mobile.main()\n");
    if(Py_FinalizeEx()<0) return 6;
    return status!=0;
}
