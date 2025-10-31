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
#define SHARED_MEM_PATH "/shared_memory"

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
    bool active = false;
};

struct USERINFO{
    USER user[MAX_USER_NUM + 1];
};

// global vars for cleanup
int server_socket;
int shared_mem_fd = -1;
USERINFO* shared_mem = nullptr;
size_t shared_mem_size = sizeof(USERINFO);

void handler(int signo) {
    int state;
    while (waitpid(-1, &state, WNOHANG) > 0);
}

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

USERINFO* initSharedMemory(){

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
        shm->user[i].active = false;
    }

    // synchronize the changes to shared memory
    if(msync(shm, shared_mem_size, MS_SYNC) == -1){
        cerr << "msync error in initSharedMemory: " << strerror(errno) << endl;
    }
    
    return shm;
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

void executeCommand(CMD &command, int user_id, string line = ""){
    int user_socket = shared_mem->user[user_id].socket;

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

    if(command.numpipein == true){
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
            dprintf(user_socket, "Unknown command: [%s].\n", args[0]);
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

void userShell(int user_id){
    int user_socket = shared_mem->user[user_id].socket;

    // initialize
    signal(SIGCHLD, handler);
    setenv("PATH", "bin:.", 1);
    vector<array<int, 2>> P; // pipes
    vector<NUMPIPE> NP; // numbered pipes

    while(true){
        dprintf(user_socket, "%% ");
        
        string line;
        string args;
        string first_args;
        bool first = true;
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

        if(line == "exit"){

            // mark user as inactive
            shared_mem->user[user_id].active = false;
            msync(shared_mem, shared_mem_size, MS_SYNC);
            return;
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
    
        // wait for all child finish
        while(wait(NULL) != -1 || errno != ECHILD);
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
    if(listen(server_socket, MAX_USER_NUM) < 0){
        cerr << "Error listening: " << strerror(errno) << endl;
        exit(1);
    }
    
    cout << "[*] Server started on port " << port << ". Waiting for client connections..." << endl;
    
    while (true) {

        // accept client connection
        int client_socket = accept(server_socket, (struct sockaddr*)&client_addr, &client_len);
        if(client_socket < 0){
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
        if(client_id == -1){
            close(client_socket); // no available user slot, try again later
            continue;
        }
        
        cout << "[*] New client connected from " << inet_ntoa(client_addr.sin_addr) << ":" << ntohs(client_addr.sin_port) << endl; // debug
        
        // store user information in shared memory
        strncpy(shared_mem->user[client_id].username, "(no name)", sizeof(shared_mem->user[client_id].username)-1);
        strncpy(shared_mem->user[client_id].ip, inet_ntoa(client_addr.sin_addr), INET_ADDRSTRLEN-1);
        shared_mem->user[client_id].port = ntohs(client_addr.sin_port);
        shared_mem->user[client_id].id = client_id;
        shared_mem->user[client_id].socket = client_socket;
        shared_mem->user[client_id].active = true;
        
        // synchronize changes to shared memory
        msync(shared_mem, shared_mem_size, MS_SYNC);

        // fork process to handle client
        pid_t pid = fork();
        
        if(pid < 0){
            cerr << "Fork failed: " << strerror(errno) << endl;
            close(client_socket);
            shared_mem->user[client_id].active = false;
            msync(shared_mem, shared_mem_size, MS_SYNC);
            continue;
        } 
        else if(pid == 0){ // child (client)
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
    munmap(shared_mem, shared_mem_size);
    close(shared_mem_fd);
    shm_unlink(SHARED_MEM_PATH);
    return 0;
}