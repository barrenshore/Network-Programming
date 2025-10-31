#include <bits/stdc++.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <semaphore.h>
using namespace std;

#define MAX_USER_NUM 30
#define MAX_BUFFER_SIZE 15000
#define USER_PIPE_PATH "user_pipe"
#define SHARED_MEM_PATH "/shared_memory"
#define SEM_NAME "/shared_sem"
sem_t* shared_sem = nullptr;

struct CMD{
    vector<string> args;
    array<int, 2> in, out; 
    int fd;
    int userpipein_id = -1;
    int userpipeout_id = -1;
    bool pipein = false;
    bool pipeout = false;
    bool pipeerr = false;
    bool redirect = false;
    bool numpipein = false; // true: prev numpipe done
    bool numpipeout = false; // true: numpipe start
    bool userpipein = false;
    bool userpipeout = false; 
};

struct NUMPIPE{
    array<int, 2> P;
    int count = -1;
};

struct USER{
    char username[32];
    char ip[INET_ADDRSTRLEN];
    int port;
    int id = -1;
    int socket = -1;
    int pid = -1;
    bool active = false;
};

struct USERINFO{
    USER user[MAX_USER_NUM + 1];
    char message[1024] = ""; // broadcasting
    bool userpipe[MAX_USER_NUM + 1][MAX_USER_NUM + 1] = {}; // [from][to]
    int fifo_from_id = -1;
    int fifo_to_id = -1;
    bool fifo_wait[MAX_USER_NUM + 1] = {};
    sem_t mutex;
};

// global vars for cleanup
int server_socket;
int shared_mem_fd = -1;
USERINFO* shared_mem = nullptr;
size_t shared_mem_size = sizeof(USERINFO);

// -------------------------------------------------------------
// -------------------- broadcast functions --------------------
// -------------------------------------------------------------

void broadcastMessage(string message, int user_id, bool logout_message = false){

    // write message to shared memory and mark the pids we need to signal
    sem_wait(&shared_mem->mutex);
    strcpy(shared_mem->message, message.c_str());

    pid_t user_pids[MAX_USER_NUM + 1];
    for(int i = 1; i <= MAX_USER_NUM; i++){
        if(logout_message){
            if(shared_mem->user[i].active && i != user_id){
                user_pids[i] = shared_mem->user[i].pid;
            }else{
                user_pids[i] = -1;
            }
        }else{
            if(shared_mem->user[i].active){
                user_pids[i] = shared_mem->user[i].pid;
            }else{
                user_pids[i] = -1;
            }
        }
    }
    sem_post(&shared_mem->mutex);
    
    // send signals outside of the critical section
    for(int i = 1; i <= MAX_USER_NUM; i++){
        if(user_pids[i] > 0){
            kill(user_pids[i], SIGUSR1);
        }
    }
}

// -----------------------------------------------------------------
// -------------------- numbered pipe functions --------------------
// -----------------------------------------------------------------
void updateNumPipes(vector<NUMPIPE> &np, CMD &command, int num = -1){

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

            // store pipefd into NUMPIPE
            NUMPIPE map;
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

        // store pipefd into NUMPIPE
        NUMPIPE map;
        map.P = pipefd;
        map.count = num;
        np.push_back(map);
    }
    return;
}

void clearNumPipes(vector<NUMPIPE> &np){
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

// -----------------------------------------------------------------------------
// -------------------- user pipe & shared memory functions --------------------
// -----------------------------------------------------------------------------
USERINFO* initSharedMemory(){

    // ensure userpipe directory exist
    struct stat st = {0};
    if(stat(USER_PIPE_PATH, &st) == -1){
        if(mkdir(USER_PIPE_PATH, 0777) == -1){
            cerr << "Error creating user pipe directory: " << strerror(errno) << endl;
            exit(1);
        }
    }

    // create or open shared memory
    shared_mem_fd = shm_open(SHARED_MEM_PATH, O_CREAT | O_RDWR, 0666);
    if(shared_mem_fd == -1){
        cerr << "Failed to open shared memory file: " << strerror(errno) << endl;
        exit(1);
    }
    
    // set the size of the file to match our structure
    if(ftruncate(shared_mem_fd, shared_mem_size) == -1){
        cerr << "Failed to set shared memory file size: " << strerror(errno) << endl;
        close(shared_mem_fd);
        exit(1);
    }
    
    // map the file into memory
    USERINFO* shm = (USERINFO*)mmap(NULL, shared_mem_size, PROT_READ | PROT_WRITE, MAP_SHARED, shared_mem_fd, 0);
    if(shm == MAP_FAILED){
        cerr << "Failed to map shared memory: " << strerror(errno) << endl;
        close(shared_mem_fd);
        exit(1);
    }
    
    // initialize shared memory
    memset(shm, 0, shared_mem_size);
    for(int i = 1; i <= MAX_USER_NUM; i++){
        shm->user[i].id = i;
        shm->user[i].socket = -1;
        shm->user[i].pid = -1;
        shm->user[i].active = false;
    }
    
    // initialize semaphore inside shared memory
    if (sem_init(&shm->mutex, 1, 1) == -1) {  // 1 for shared between processes, 1 for initial value
        cerr << "Failed to initialize semaphore: " << strerror(errno) << endl;
        munmap(shm, shared_mem_size);
        close(shared_mem_fd);
        exit(1);
    }
    
    return shm;
}

string getUserPipePath(int from_id, int to_id) {
    return string(USER_PIPE_PATH) + "/" + to_string(from_id) + "_" + to_string(to_id);
}    

// -----------------------------------------------------------
// -------------------- command functions --------------------
// -----------------------------------------------------------
void clearCommand(CMD &command){
    command.args.clear();
    command.in.fill(0);
    command.out.fill(0);
    command.fd = 0;
    command.userpipein_id = -1;
    command.userpipeout_id = -1;
    command.pipein = false;
    command.pipeout = false;
    command.pipeerr = false;
    command.redirect = false;
    command.numpipein = false;
    command.numpipeout = false;
    command.userpipein = false;
    command.userpipeout = false;
    return;
}

void executeCommand(CMD &command, int user_id, string line = ""){
    int user_socket = shared_mem->user[user_id].socket;
    bool userpipein_valid = false;
    bool userpipeout_valid = false;

    cout << "[*] Execute user " << user_id << "'s command: " << line << endl; // debug
    
    // build-in commands
    if(command.args[0] == "setenv"){
        setenv(command.args[1].c_str(), command.args[2].c_str(), 1);
        return;
    }
    else if(command.args[0] == "printenv"){
        if(const char* var = getenv(command.args[1].c_str())){
            dprintf(user_socket, "%s\n", var);
        }
        return;
    }
    else if(command.args[0] == "who"){
        dprintf(user_socket, "<ID>\t<nickname>\t<IP:port>\t<indicate me>\n");
        for(int i = 1 ; i <= MAX_USER_NUM; i++){
            if(shared_mem->user[i].active){
                dprintf(user_socket, "%d\t%s\t%s:%d", i, shared_mem->user[i].username, shared_mem->user[i].ip, shared_mem->user[i].port);
                if(i == user_id) dprintf(user_socket, "\t<-me");
                dprintf(user_socket, "\n");
            }
        }
        return;
    }
    else if(command.args[0] == "name"){
        if(command.args.size() >= 2){
            string name = command.args[1];
            bool name_exists = false;

            sem_wait(&shared_mem->mutex);
            for(int i = 1; i <= MAX_USER_NUM; i++){
                if(shared_mem->user[i].active && i != user_id && shared_mem->user[i].username == name){
                    name_exists = true;
                    break;
                }
            }
            sem_post(&shared_mem->mutex);

            if(name_exists){
                dprintf(user_socket, " *** User '%s' already exists. ***\n", name.c_str());
            }else{
                sem_wait(&shared_mem->mutex);
                strcpy(shared_mem->user[user_id].username, name.c_str());
                sem_post(&shared_mem->mutex);
                
                // broadcast name change 
                string message = "*** User from " + string(shared_mem->user[user_id].ip) + ":" + to_string(shared_mem->user[user_id].port) + " is named '" + name +"'. ***";
                broadcastMessage(message, user_id, false);
            }
        }
        return;
    }
    else if(command.args[0] == "tell"){
        if(command.args.size() >= 3){
            int target_id = stoi(command.args[1]);
            if(shared_mem->user[target_id].active && target_id >= 1 && target_id <= 30){
                string message = "*** " + string(shared_mem->user[user_id].username) + " told you ***: ";
                for(int i = 2; i < command.args.size(); i++){
                    message += command.args[i];
                    if(i < command.args.size()-1) message += " ";
                }

                // message to target
                sem_wait(&shared_mem->mutex);
                strcpy(shared_mem->message, message.c_str());
                int tell_pid = shared_mem->user[target_id].pid;
                sem_post(&shared_mem->mutex);
                kill(tell_pid, SIGUSR1);
            }else{
                dprintf(user_socket, " *** Error: user #%d does not exist yet. ***\n", target_id);
            }
        }
        return;
    }
    else if(command.args[0] == "yell"){
        if(command.args.size() >= 2){

            // broadcast message
            string message = "*** " + string(shared_mem->user[user_id].username) + " yelled ***: ";
            for(int i = 1; i < command.args.size(); i++){
                message += command.args[i];
                if(i < command.args.size()-1) message += " ";
            }
            broadcastMessage(message, user_id, false);
        }
        return;
    }

    if(command.userpipein){

        // check if source id illegal or userpipe not exist
        if(command.userpipein_id <= 0 || command.userpipein_id > MAX_USER_NUM || !shared_mem->user[command.userpipein_id].active){
            dprintf(user_socket, "*** Error: user #%d does not exist yet. ***\n", command.userpipein_id);
        }
        else if(!shared_mem->userpipe[command.userpipein_id][user_id]){
            dprintf(user_socket, "*** Error: the pipe #%d->#%d does not exist yet. ***\n", command.userpipein_id, user_id);
        }
        else{ // userpipe exist
            userpipein_valid = true;
            string message =  "*** " + string(shared_mem->user[user_id].username) + " (#" + to_string(user_id) + ") just received from " + string(shared_mem->user[command.userpipein_id].username) + " (#" + to_string(command.userpipein_id) + ") by '";
            message += line;
            message += "' ***";
            broadcastMessage(message, user_id, false);
            usleep(100000); // prevent too fast to next signal, i.e. cat test.html <3 >2
        }
    }

    if(command.userpipeout){
        
        // check if target id illegal or pipe already exist
        if(command.userpipeout_id <= 0 || command.userpipeout_id > MAX_USER_NUM || !shared_mem->user[command.userpipeout_id].active){
            dprintf(user_socket, "*** Error: user #%d does not exist yet. ***\n", command.userpipeout_id);
        }
        else if(shared_mem->userpipe[user_id][command.userpipeout_id]){
            dprintf(user_socket, " *** Error: the pipe #%d->#%d already exists. ***\n", user_id, command.userpipeout_id);
        }else{ // userpipe create
            userpipeout_valid = true;
            string message = "*** " + string(shared_mem->user[user_id].username) + " (#" + to_string(user_id) + ") just piped '";
            message += line;
            message += "' to " + string(shared_mem->user[command.userpipeout_id].username) + " (#" + to_string(command.userpipeout_id) + ") ***"; 
            broadcastMessage(message, user_id, false);
        }
    }

    if(command.numpipein){
        close(command.in[1]); // close until numpipe done (if exist)
    }

    pid_t pid = fork();
    if(pid < 0){
        // wait for all child finish
        while(wait(NULL) != -1 || errno != ECHILD);
        pid = fork();
    }

    if(pid == 0){ // child
        char *args[command.args.size()+1];
        for(int i = 0; i < command.args.size(); i++){
            args[i] = strdup(command.args[i].c_str());
        }
        args[command.args.size()] = NULL;

        // redirections
        dup2(user_socket, STDOUT_FILENO); // redirect stdout to user
        dup2(user_socket, STDERR_FILENO); // redirect stderr to user

        // userpipein
        if(command.userpipein){
            int userpipein_fd = -1;

            if(userpipein_valid){
                string userpipe_path = getUserPipePath(command.userpipein_id, user_id);
                userpipein_fd = open(userpipe_path.c_str(), O_RDONLY | O_NONBLOCK);
                if(userpipein_fd < 0){
                    cerr << "failed to open userpipe: " << strerror(errno) << endl;
                    userpipein_fd = open("/dev/null", O_RDONLY); // stdin: EOF
                    return;
                }

                // inactivate pipe after used
                sem_wait(&shared_mem->mutex);
                shared_mem->userpipe[command.userpipein_id][user_id] = false;
                sem_post(&shared_mem->mutex);
            }else{
                userpipein_fd = open("/dev/null", O_RDONLY); // stdin: EOF
            }
            dup2(userpipein_fd, STDIN_FILENO);
            close(userpipein_fd);
        }

        // userpipeout
        if(command.userpipeout){
            int userpipeout_fd = -1;

            if(userpipeout_valid){
                // get fifo path
                string userpipe_path = getUserPipePath(user_id, command.userpipeout_id);
                
                // remove any existing file at that location
                unlink(userpipe_path.c_str());
                
                // create fifo
                if(mkfifo(userpipe_path.c_str(), 0666) == -1){
                    cerr << "mkfifo failed: " << strerror(errno) << endl;
                    return;
                }

                sem_wait(&shared_mem->mutex);
                shared_mem->fifo_from_id = user_id;
                shared_mem->fifo_to_id = command.userpipeout_id;
                shared_mem->fifo_wait[user_id] = true;
                int reader_pid = shared_mem->user[command.userpipeout_id].pid;
                sem_post(&shared_mem->mutex);

                // signal to reader
                kill(reader_pid, SIGUSR2);
                
                // busy waiting for reader to read
                while(shared_mem->fifo_wait[user_id]);

                userpipeout_fd = open(userpipe_path.c_str(), O_WRONLY);

                if(userpipeout_fd < 0){
                    cerr << "failed to open userpipe: " << strerror(errno) << endl;
                    userpipeout_fd = open("/dev/null", O_WRONLY); // stdout: dump all
                    return;
                }else{

                    // activate pipe
                    sem_wait(&shared_mem->mutex);
                    shared_mem->userpipe[user_id][command.userpipeout_id] = true;
                    sem_post(&shared_mem->mutex);
                }
            }else{
                userpipeout_fd = open("/dev/null", O_WRONLY); // stdout: dump all
            }
            dup2(userpipeout_fd, STDOUT_FILENO);
            close(userpipeout_fd);
        }

        if(command.pipein){
            dup2(command.in[0], STDIN_FILENO);
            close(command.in[0]);
        }
        if(command.pipeout){
            dup2(command.out[1], STDOUT_FILENO);
            if(command.pipeerr){
                dup2(command.out[1], STDERR_FILENO);
            }
            close(command.out[1]);
        }
        if(command.redirect){
            dup2(command.fd, STDOUT_FILENO);
            close(command.fd);
        }

        int status = execvp(args[0], args); // executing task i.e. ls, cat, ...
        if(status == -1 && errno == ENOENT){
            dprintf(user_socket, "Unknown command: [%s].\n", args[0]);
            exit(0);
        }
    }

    // parent

    // close unused file descriptor
    if(command.pipein){
        close(command.in[0]);
    }
    if((command.pipeout || command.pipeerr) && command.numpipeout == false){
        close(command.out[1]); // do not close if numpipe not done (if exist)
    }
    if(command.redirect){
        close(command.fd);
    }

    return;
}

// --------------------------------------------------------
// -------------------- user functions --------------------
// --------------------------------------------------------
void userShell(int user_id){
    int user_socket = shared_mem->user[user_id].socket;

    // initial env
    setenv("PATH", "bin:.", 1);
    vector<array<int, 2>> P; // pipes
    vector<NUMPIPE> NP; // numbered pipes

    // welcome message
    dprintf(user_socket, "****************************************\n");
    dprintf(user_socket, "** Welcome to the information server. **\n");
    dprintf(user_socket, "****************************************\n");

    // login message (broadcasting)
    string login_message = "*** User '" + string(shared_mem->user[user_id].username) + "' entered from " + string(shared_mem->user[user_id].ip) + ":" + to_string(shared_mem->user[user_id].port) + ". ***";
    broadcastMessage(login_message, user_id, false);

    while(true){
        dprintf(user_socket, "%% ");
        
        string line;
        string args;
        string first_args;
        bool first = true;
        bool userpipeout = false;
        CMD command;
        char buffer[1];

        // getline
        while(recv(user_socket, buffer, 1, 0)){
            if(buffer[0] == '\r'){
                continue;
            }
            if(buffer[0] == '\n'){
                break;
            }
            line.append(buffer, 1);
        }

        if(line.empty()){
            continue;
        }

        if (line == "exit") {

            // logout message (broadcasting)
            string logout_message = "*** User '" + string(shared_mem->user[user_id].username) + "' left. ***";
            broadcastMessage(logout_message, user_id, true);

            cout << "[*] User " << shared_mem->user[user_id].id << ": " << shared_mem->user[user_id].username << " logout" << endl; // debug

            sem_wait(&shared_mem->mutex);

            // remove userpipes related to user
            for(int i = 1; i <= MAX_USER_NUM; i++){
                if(shared_mem->userpipe[user_id][i]){
                    string userpipe_path = getUserPipePath(user_id, i);
                    unlink(userpipe_path.c_str());
                    shared_mem->userpipe[user_id][i] = false;
                }
                if(shared_mem->userpipe[i][user_id]){
                    string userpipe_path = getUserPipePath(i, user_id);
                    unlink(userpipe_path.c_str());
                    shared_mem->userpipe[i][user_id] = false;
                }
                
            }

            // mark user as inactive
            shared_mem->user[user_id].active = false;

            sem_post(&shared_mem->mutex);

            return;
        }
        
        stringstream ss(line);
        while(getline(ss, args, ' ')){
            
            // distinct yell or tell string i.e. "yell 2 you can use 'cat <1'"
            if(first){
                first_args = args;
            }
            first = false;

            if(first_args != "tell" && first_args != "yell"){

                // dealing with user pipe
                if(args.length() >= 2 && args[0] == '<'){
                    string numstr = "";
                    for (char c : args) { 
                        if (isdigit(c)) { 
                            numstr += c;
                        } 
                    }
                    int source_id = stoi(numstr);
                    command.userpipein = true;
                    command.userpipein_id = source_id;
                    continue; // i.e. cat <2 | number 
                }
                if(args.length() >= 2 && args[0] == '>'){
                    string numstr = "";
                    for (char c : args) { 
                        if (isdigit(c)) { 
                            numstr += c;
                        } 
                    }
                    int target_id = stoi(numstr);
                    userpipeout = true;
                    command.userpipeout = true;
                    command.userpipeout_id = target_id;
                    continue; // i.e. cat >1 <2
                }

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
                        executeCommand(command, user_id, line);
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
                        executeCommand(command, user_id, line);
                        clearCommand(command);
                        continue;
                    }
                    
                    // numbered pipe
                    if(args[0] == '!'){
                        command.pipeerr = true;
                    }
            
                    string numstr = "";
                    for(char c : args){ 
                        if(isdigit(c)){ 
                            numstr += c;
                        } 
                    }
                    int num = stoi(numstr);

                    updateNumPipes(NP, command, num);

                    // execute command immediately
                    executeCommand(command, user_id, line);
                    clearCommand(command);
                    continue;
                }
            }
            command.args.push_back(args);
        }

        if (command.args.empty()) { // i.e. redirect or end with numpipe
            continue;
        }
    
        if (!P.empty()) {
            command.pipein = true;
            command.in = P.back();
        }
    
        updateNumPipes(NP, command);
        clearNumPipes(NP);
        executeCommand(command, user_id, line);
        clearCommand(command);
        P.clear();

        if(userpipeout){ // do not wait for userpipeout
            continue;
        }
    
        // wait for all child finish
        while(wait(NULL) != -1 || errno != ECHILD);
    }
}

// -----------------------------------------------------------
// -------------------- handler functions --------------------
// -----------------------------------------------------------
void sigchld_handler(int signo){
    int status;
    while (waitpid(-1, &status, WNOHANG) > 0);
}

void sigint_handler(int signo){
    cout << endl << "[*] Received SIGINT. Cleaning up and exiting..." << endl;
    
    // close server socket
    if(server_socket > 0){
        close(server_socket);
    }

    // remove all userpipe
    for(int i = 1; i < MAX_USER_NUM; i++){
        for(int j = 1; j < MAX_USER_NUM; j++){
            string userpipe_path = getUserPipePath(i, j);
            unlink(userpipe_path.c_str());
        }
    }

    // clean up semaphore
    if(shared_mem != nullptr) {
        sem_destroy(&shared_mem->mutex);
    }
    
    // clean up shared memory
    if(shared_mem != nullptr){
        munmap(shared_mem, shared_mem_size);
    }
    if(shared_mem_fd > 0){
        close(shared_mem_fd);
        shm_unlink(SHARED_MEM_PATH);
    }
    
    exit(0);
}

void message_handler(int signo){
    int user_socket;
    for(int i = 1; i <= MAX_USER_NUM; i++){
        if(shared_mem->user[i].active){
            user_socket = shared_mem->user[i].socket;
        }
    }
    dprintf(user_socket, "%s\n", shared_mem->message);
}

void userpipe_handler(int signo){
    int from_id, to_id, user_id = -1;

    sem_wait(&shared_mem->mutex);
    from_id = shared_mem->fifo_from_id;
    to_id = shared_mem->fifo_to_id;

    // get user id
    int pid = getpid();
    for(int i = 1; i <= MAX_USER_NUM; i++){
        if(shared_mem->user[i].pid == pid){
            user_id = shared_mem->user[i].id;
            break;
        }
    }
    sem_post(&shared_mem->mutex);

    // if user is intended recipient -> read FIFO
    if(to_id == user_id){
        string userpipe_path = getUserPipePath(from_id, to_id);
        int read_fd = open(userpipe_path.c_str(), O_RDONLY | O_NONBLOCK);
        if(read_fd < 0){
            cerr << "Reader failed to open userpipe: " << strerror(errno) << endl;
        }else{
            sem_wait(&shared_mem->mutex);
            pid_t from_pid = shared_mem->user[from_id].pid;
            sem_post(&shared_mem->mutex);
            kill(from_pid, SIGUSR2); // signal back to writer
        }
    }

    // signal back to writer -> enable read FIFO
    if(from_id == user_id){
        sem_wait(&shared_mem->mutex);
        shared_mem->fifo_wait[shared_mem->fifo_from_id] = false;
        sem_post(&shared_mem->mutex);
    }
}

int main(int argc, char *argv[]){
    if(argc != 2){
        cerr << "Usage: " << argv[0] << " <port>" << endl;
        exit(0);
    }
    
    int port = atoi(argv[1]);
    struct sockaddr_in server_addr, client_addr;
    socklen_t client_len = sizeof(client_addr);
    
    // initialize shared memory
    shared_mem = initSharedMemory();
    
    // set up signal handlers
    signal(SIGCHLD, sigchld_handler);
    signal(SIGINT, sigint_handler);
    
    // create server socket
    server_socket = socket(AF_INET, SOCK_STREAM, 0); // AF_INET: IPv4, SOCK_STREAM: TCP
    if(server_socket < 0){
        cerr << "Error creating socket: " << strerror(errno) << endl;
        exit(1);
    }
    
    // set socket options to reuse address
    int opt = 1;
    if(setsockopt(server_socket, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0){ // SOL_SOCKET: option applies to socket layer, SO_REUSEADDR: reuse IP + port
        cerr << "Error setting socket options: " << strerror(errno) << endl;
        exit(1);
    }
    
    // prepare server address structure
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET; // IPv4
    server_addr.sin_addr.s_addr = INADDR_ANY; // allowed any client to connect the server
    server_addr.sin_port = htons(port);
    
    // bind socket to address
    if(bind(server_socket, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0){
        cerr << "Error binding socket: " << strerror(errno) << endl;
        exit(1);
    }
    
    // listen for connections (up to 30)
    if (listen(server_socket, MAX_USER_NUM) < 0) {
        cerr << "Error listening: " << strerror(errno) << endl; 
        exit(1);
    }
    
    cout << "[*] Server started on port " << port << ". Waiting for client connections..." << endl;

    while (true) {

        // accept client connection
        int client_socket = accept(server_socket, (struct sockaddr*)&client_addr, &client_len);
        if (client_socket < 0) {
            cerr << "Error accepting connection: " << strerror(errno) << endl;
            continue;
        }
        
        // get next available client ID
        int client_id = -1;
        for(int i = 1; i <= MAX_USER_NUM; i++){
            if(!shared_mem->user[i].active){
                client_id = i;
                break;
            }
        }
        if (client_id == -1) {
            close(client_socket); // no available user slot, try again later
            continue;
        }
        
        cout << "[*] New client connected from " << inet_ntoa(client_addr.sin_addr) << ":" << ntohs(client_addr.sin_port) << endl; // debug

        // store user information in shared memory
        sem_wait(&shared_mem->mutex);
        strncpy(shared_mem->user[client_id].username, "(no name)", sizeof(shared_mem->user[client_id].username)-1);
        strncpy(shared_mem->user[client_id].ip, inet_ntoa(client_addr.sin_addr), INET_ADDRSTRLEN-1);
        shared_mem->user[client_id].port = ntohs(client_addr.sin_port);
        shared_mem->user[client_id].id = client_id;
        shared_mem->user[client_id].socket = client_socket;
        shared_mem->user[client_id].active = true;
        sem_post(&shared_mem->mutex);

        // fork process to handle client
        pid_t pid = fork();
        
        if(pid < 0){
            cerr << "Fork failed: " << strerror(errno) << endl;
            close(client_socket);
            sem_wait(&shared_mem->mutex);
            shared_mem->user[client_id].active = false;
            sem_post(&shared_mem->mutex);
            continue;
        } 
        else if(pid == 0){ // child (client)
            signal(SIGUSR1, message_handler); // listen for message
            signal(SIGUSR2, userpipe_handler); // FIFO open used
            sem_wait(&shared_mem->mutex);
            shared_mem->user[client_id].pid = getpid();
            sem_post(&shared_mem->mutex);

            close(server_socket);
            userShell(client_id);
            close(client_socket);
            exit(0);
        } 

        // parent
        close(client_socket); 
    }
    
    // clean up (will not reach here due to infinite loop, cleanup is handled by signal handler)
    close(server_socket);
    sem_destroy(&shared_mem->mutex);
    munmap(shared_mem, shared_mem_size);
    close(shared_mem_fd);
    shm_unlink(SHARED_MEM_PATH);
    return 0;
}