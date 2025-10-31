#include <bits/stdc++.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/resource.h>
using namespace std;

struct CMD{
    vector<string> args;
    array<int, 2> in, out; 
    int fd;
    bool pipein = false;
    bool pipeout = false;
    bool pipeerr = false;
    bool redirect = false;
    bool numpipein = false; // true: prev numpipe done
    bool numpipeout = false; // true: numpipe start
};

struct MAP{ // numbered pipes used
    array<int, 2> P;
    int count = -1;
};

void handler(int signo) {
    int state;
    while (waitpid(-1, &state, WNOHANG) > 0);
}

void clearCommand(CMD &command){
    command.args.clear();
    command.in.fill(0);
    command.out.fill(0);
    command.fd = 0;
    command.pipein = false;
    command.pipeout = false;
    command.pipeerr = false;
    command.redirect = false;
    command.numpipein = false;
    command.numpipeout = false;
    return;
}

void executeCommand(CMD &command){

    // build-in commands
    if(command.args[0] == "setenv"){
        setenv(command.args[1].c_str(), command.args[2].c_str(), 1);
        return;
    }
    else if(command.args[0] == "printenv"){
        if(const char* var = getenv(command.args[1].c_str())){
            cout << var << endl;
        }
        return;
    }
    else if(command.args[0] == "exit"){
        exit(0);
    }

    if(command.numpipein == true){
        close(command.in[1]); // close until numpipe done (if exist)
    }

    pid_t pid = fork();
    if(pid < 0){
        // wait for all child finish
        while(wait(NULL) != -1 || errno != ECHILD);
        pid = fork();
        //exit(0);
    }

    if(pid == 0){ // child
        char *args[command.args.size()+1];

        for(int i = 0; i < command.args.size(); i++){
            args[i] = strdup(command.args[i].c_str());
        }
        args[command.args.size()] = NULL;

        // redirections
        if(command.pipein == true){
            dup2(command.in[0], STDIN_FILENO);
            close(command.in[0]);
        }
        if(command.pipeout == true){
            dup2(command.out[1], STDOUT_FILENO);
            if(command.pipeerr == true){
                dup2(command.out[1], STDERR_FILENO);
            }
            close(command.out[1]);
        }
        if(command.redirect == true){
            dup2(command.fd, STDOUT_FILENO);
            close(command.fd);
        }

        int status = execvp(args[0], args); // executing task i.e. ls, cat, ...
        if(status == -1 && errno == ENOENT){
            cerr << "Unknown command: [" << args[0] << "]." << endl;
            exit(0);
        }
    }

    // parent

    // close unused file descriptor
    if(command.pipein == true){
        close(command.in[0]);
    }
    if((command.pipeout == true || command.pipeerr == true) && command.numpipeout == false){
        close(command.out[1]); // do not close if numpipe not done (if exist)
    }
    if(command.redirect == true){
        close(command.fd);
    }

    return;
}

void updateNumPipes(vector<MAP> &np, CMD &command, int num = -1){

    // update numbered pipes (if exist)
    if(!np.empty()){ 

        // update count
        for(int i = 0; i < np.size(); i++){
            np[i].count--;
        }

        // STDIN (if any)
        for(int i = 0; i < np.size(); i++){
            if(np[i].count == 0){ // i.e. ls |1 cat |1 or ls |1 cat
                command.pipein = true;
                command.in = np[i].P;
                command.numpipein = true;
            }
        }

        // STDOUT
        if(num != -1){ // numbered pipe continued i.e. ls |1 ... |1 cat |1

            // merge numbered pipe exist
            for(int i = 0; i < np.size(); i++){
                if(np[i].count == num){ 
                    command.pipeout = true;
                    command.out = np[i].P;
                    command.numpipeout = true; 
                    return;
                }
            }

            // merge numbered pipe not exist

            // create pipe
            array<int, 2> pipefd;
            if(pipe(pipefd.data()) == -1){
                cerr << "pipe error: " << strerror(errno) << endl;
                exit(0);
            }

            command.pipeout = true;
            command.out = pipefd;
            command.numpipeout = true; 

            // store pipefd into NP
            MAP map;
            map.P = pipefd;
            map.count = num;
            np.push_back(map);

            return;
        }
        
        // end of numbered pipe i.e. ls |1 ... |1 cat
        return;
    }

    // update numbered pipe (if not exist or new numbered pipe)
    if(num != -1){ 

        // create pipe
        array<int, 2> pipefd;
        if(pipe(pipefd.data()) == -1){
            cerr << "pipe error: " << strerror(errno) << endl;
            exit(0);
        }
        command.pipeout = true;
        command.out = pipefd;
        command.numpipeout = true;

        // store pipefd into NP
        MAP map;
        map.P = pipefd;
        map.count = num;
        np.push_back(map);
    }
    return;
}

void clearNumPipes(vector<MAP> &np){
    bool done = true;
    if(!np.empty()){
        for(int i = 0; i < np.size(); i++){
            if(np[i].count > 0){
                return;
            } 
        }
        np.clear();
    }
    return;
}

int main(){
    signal(SIGCHLD, handler); // used for clean up zombie process

    // initialize
    setenv("PATH", "bin:.", 1);
    vector<array<int, 2>> P; // pipes
    vector<MAP> NP; // numbered pipes

    while(true){
        cout << "% ";

        string line;
        string args;
        CMD command;

        getline(cin, line);
        if(line.empty()){ // empty line does not count as one line
            continue;
        }
        
        stringstream ss(line);

        while(getline(ss, args, ' ')){

            // dealing with pipe and redirect
            if(args[0] == '|' || args[0] == '!' || args[0] == '>'){

                // STDIN
                if(!P.empty()){
                    command.pipein = true;
                    command.in = P.back();
                }

                for(int i = 0; i < NP.size(); i++){
                    if(NP[i].count == 1){ // i.e. ls |1 cat | cat
                        command.pipein = true;
                        command.in = NP[i].P;
                        command.numpipein = true;
                        NP[i].count = 0;
                    }
                }

                //STDOUT

                // redirect
                if(args == ">"){

                    // open file
                    getline(ss, args, ' ');
                    string filename = args;
                    int fd = open(filename.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
                    if (fd == -1) {
                        cerr << "failed to open file: " << strerror(errno) << endl;
                        exit(0);
                    }
                    command.redirect = true;
                    command.fd = fd;

                    updateNumPipes(NP, command);
                    clearNumPipes(NP);
                    executeCommand(command);
                    clearCommand(command);
                    P.clear();

                    // wait for all child finish
                    while(wait(NULL) != -1 || errno != ECHILD);
                    break;
                }

                // ordinary pipe
                if(args == "|"){

                    // create pipe
                    array<int, 2> pipefd;
                    if(pipe(pipefd.data()) == -1){
                        cerr << "pipe error: " << strerror(errno) << endl;
                        exit(0);
                    }
                    command.pipeout = true;
                    command.out = pipefd;
                    P.push_back(pipefd);
                    executeCommand(command);
                    clearCommand(command);
                    continue;
                }
                
                // numbered pipe
                if(args[0] == '!'){
                    command.pipeerr = true;
                }
        
                string numstr = "";
                int num = 0;
                for(char c : args){ 
                    if(isdigit(c)){ 
                        numstr += c;
                    } 
                    if(c == '+'){
                        num += stoi(numstr);
                        numstr = "";
                    }
                }
                num += stoi(numstr);

                updateNumPipes(NP, command, num);

                // execute command immediately
                executeCommand(command);
                clearCommand(command);
                continue;
            }
            command.args.push_back(args);
        }

        if(command.args.empty()){ // i.e. redirect or end with numpipe
            continue;
        }

        if(!P.empty()){
            command.pipein = true;
            command.in = P.back();
        }

        updateNumPipes(NP, command);
        clearNumPipes(NP);
        executeCommand(command);
        clearCommand(command);
        P.clear();

        // wait for all child finish
        while(wait(NULL) != -1 || errno != ECHILD);
    }
    return 0;
}