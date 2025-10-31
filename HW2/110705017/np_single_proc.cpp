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
using namespace std;

#define MAX_USER_NUM 30
#define MAX_BUFFER_SIZE 15000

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
    string username;
    string ip;
    int port;
    int id = -1;
    int socket = -1;
    bool active = false;
    map<string, string> env_vars;
    vector<NUMPIPE> num_pipes;
};

struct USERPIPE{
    array<int, 2> P;
    int from_id = -1;
    int to_id = -1;
    bool active = false;
};

// global vars
USER user[MAX_USER_NUM + 1];
vector<USERPIPE> userpipe;
fd_set master_fdset;
int max_fd; // maximum fd number

void handler(int signo){
    int state;
    while (waitpid(-1, &state, WNOHANG) > 0);
}

void broadcastMessage(string &message){
    for(int i = 1; i <= MAX_USER_NUM; i++){
        if(user[i].active){
            dprintf(user[i].socket, "%s\n", message.c_str());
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

// -------------------------------------------------------------
// -------------------- user pipe functions --------------------
// -------------------------------------------------------------
int getUserPipe(int from_id, int to_id){
    for(int i = 0; i < userpipe.size(); i++){
        if(userpipe[i].from_id == from_id && userpipe[i].to_id == to_id && userpipe[i].active){
            return i;
        }
    }
    return -1;
}

int createUserPipe(int from_id, int to_id){
    if(getUserPipe(from_id, to_id) != -1){
        return -1; // pipe already exist
    }
    if(from_id <= 0 || from_id > MAX_USER_NUM || !user[from_id].active){
        return -2; // sender doesn't exist
    }
    if(to_id <= 0 || to_id > MAX_USER_NUM || !user[to_id].active){
        return -3; // receiver doesn't exist
    }

    // create user pipe
    USERPIPE new_pipe;
    new_pipe.from_id = from_id;
    new_pipe.to_id = to_id;
    new_pipe.active = true;

    if(pipe(new_pipe.P.data()) == -1){
        cerr << "pipe error: " << strerror(errno) << endl;
        return -4; // pipe error
    }

    userpipe.push_back(new_pipe);
    return userpipe.size() - 1;
}

void removeUserPipe(int user_id){
    for(auto it = userpipe.begin(); it != userpipe.end();){
        if(it->from_id == user_id || it->to_id == user_id){
            if(it->active){
                close(it->P[0]);
                close(it->P[1]);
            }
            it = userpipe.erase(it);
        }else{
            it++;
        }
    }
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
    int user_socket = user[user_id].socket;

    cout << "[*] Execute user " << user_id << "'s command: " << line << endl; // debug

    // build-in commands
    if(command.args[0] == "setenv"){
        user[user_id].env_vars[command.args[1]] = command.args[2];
        return;
    }
    else if(command.args[0] == "printenv"){
        auto var = user[user_id].env_vars.find(command.args[1]);
        if(var != user[user_id].env_vars.end()){
            dprintf(user_socket, "%s\n", var->second.c_str());
        }
        return;
    }
    else if(command.args[0] == "who"){
        dprintf(user_socket, "<ID>\t<nickname>\t<IP:port>\t<indicate me>\n");
        for(int i = 1 ; i <= MAX_USER_NUM; i++){
            if(user[i].active){
                dprintf(user_socket, "%d\t%s\t%s:%d", i, user[i].username.c_str(), user[i].ip.c_str(), user[i].port);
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
            for(int i = 1; i <= MAX_USER_NUM; i++){
                if(user[i].active && i != user_id && user[i].username == name){
                    name_exists = true;
                    break;
                }
            }
            if(name_exists){
                dprintf(user_socket, " *** User '%s' already exists. ***\n", name.c_str());
            }else{
                user[user_id].username = name;
                string message = "*** User from " + user[user_id].ip + ":" + to_string(user[user_id].port) + " is named '" + name +"'. ***";
                broadcastMessage(message);
            }
        }
        return;
    }
    else if(command.args[0] == "tell"){
        if(command.args.size() >= 3){
            int target_id = stoi(command.args[1]);
            if(user[target_id].active && target_id >= 1 && target_id <= 30){
                string message = "*** " + user[user_id].username + " told you ***: ";
                for(int i = 2; i < command.args.size(); i++){
                    message += command.args[i];
                    if(i < command.args.size()-1) message += " ";
                }
                message += "\n";
                dprintf(user[target_id].socket, "%s", message.c_str());
            }else{
                dprintf(user_socket, " *** Error: user #%d does not exist yet. ***\n", target_id);
            }
        }
        return;
    }
    else if(command.args[0] == "yell"){
        if(command.args.size() >= 2){
            string message = "*** " + user[user_id].username + " yelled ***: ";
            for(int i = 1; i < command.args.size(); i++){
                message += command.args[i];
                if(i < command.args.size()-1) message += " ";
            }
            broadcastMessage(message);
        }
        return;
    }

    // userpipein
    if(command.userpipein){
        int pipe_idx = getUserPipe(command.userpipein_id, user_id);
        if(pipe_idx == -1){ // userpipe not exist

            // check if source id illegal or userpipe not exist
            if(command.userpipein_id <= 0 || command.userpipein_id > MAX_USER_NUM || !user[command.userpipein_id].active){
                dprintf(user_socket, "*** Error: user #%d does not exist yet. ***\n", command.userpipein_id);
            }else{
                dprintf(user_socket, "*** Error: the pipe #%d->#%d does not exist yet. ***\n", command.userpipein_id, user_id);
            }

            // prevent blocking by input
            command.pipein = true;
            command.in[0] = open("/dev/null", O_RDONLY); // stdin: EOF

        }else{ // userpipe exist
            
            // assign pipein with userpipe
            command.pipein = true;
            command.in[0] = userpipe[pipe_idx].P[0];
            command.in[1] = userpipe[pipe_idx].P[1];

            // broadcast pipe received
            string message =  "*** " + user[user_id].username + " (#" + to_string(user_id) + ") just received from " + user[command.userpipein_id].username + " (#" + to_string(command.userpipein_id) + ") by '";
            message += line;
            message += "' ***";
            broadcastMessage(message);

            // inactivate pipe after used
            userpipe[pipe_idx].active = false;
        }
    }

    // userpipeout
    if(command.userpipeout){

        // check if target id illegal or pipe already exist
        if(command.userpipeout_id <= 0 || command.userpipeout_id > MAX_USER_NUM || !user[command.userpipeout_id].active){
            dprintf(user_socket, "*** Error: user #%d does not exist yet. ***\n", command.userpipeout_id);
            command.pipeout = true;
            command.out[1] = open("/dev/null", O_WRONLY); // stdout: dump all
        }else if(getUserPipe(user_id, command.userpipeout_id) != -1){
            dprintf(user_socket, " *** Error: the pipe #%d->#%d already exists. ***\n", user_id, command.userpipeout_id);
            command.pipeout = true;
            command.out[1] = open("/dev/null", O_WRONLY); // stdout: dump all
        }else{ 

            // create userpipe
            int pipe_idx = createUserPipe(user_id, command.userpipeout_id);
            if(pipe_idx >= 0){

                // assign pipeout with userpipe
                command.pipeout = true;
                command.out[0] = userpipe[pipe_idx].P[0];
                command.out[1] = userpipe[pipe_idx].P[1];
            
                // broadcast pipe created
                string message = "*** " + user[user_id].username + " (#" + to_string(user_id) + ") just piped '";
                message += line;
                message += "' to " + user[command.userpipeout_id].username + " (#" + to_string(command.userpipeout_id) + ") ***"; 
                broadcastMessage(message);
            }else{
                cerr << "error creating user pipe: " << strerror(errno) << endl;
            }
        }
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

        // set environment variables
        for(const auto &env_pair : user[user_id].env_vars){
            setenv(env_pair.first.c_str(), env_pair.second.c_str(), 1);
        }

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

        for(int i = 1; i <= MAX_USER_NUM; i++){ // close all user socket
            if(user[i].active && user[i].socket > 0){
                close(user[i].socket);
            }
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

// --------------------------------------------------------
// -------------------- user functions --------------------
// --------------------------------------------------------
void initUser(int user_socket, struct sockaddr_in user_addr){

    // find a free user id
    int user_id = -1;
    for(int i = 1; i <= MAX_USER_NUM; i++){
        if (!user[i].active) {
            user_id = i;
            break;
        }
    }

    if(user_id == -1){ // no available user slot, try again later
        close(user_socket);
        return;
    }

    // initialize user data
    user[user_id].username = "(no name)";
    user[user_id].ip = inet_ntoa(user_addr.sin_addr);
    user[user_id].port = ntohs(user_addr.sin_port);
    user[user_id].id = user_id;
    user[user_id].socket = user_socket;
    user[user_id].active = true;
    user[user_id].env_vars.clear();
    user[user_id].num_pipes.clear();

    // intialize the env
    user[user_id].env_vars["PATH"] = "bin:.";
    
    // add user_socket to master_fdset
    FD_SET(user_socket, &master_fdset);

    // update max_fd
    if(user_socket > max_fd){
        max_fd = user_socket;
    }

    // welcome message
    dprintf(user_socket, "****************************************\n");
    dprintf(user_socket, "** Welcome to the information server. **\n");
    dprintf(user_socket, "****************************************\n");

    // login message (broadcasting)
    string login_message = "*** User '" + user[user_id].username + "' entered from " + user[user_id].ip + ":" + to_string(user[user_id].port) + ". ***";
    broadcastMessage(login_message);

    // initial shell prompt
    dprintf(user_socket, "%% ");
}

void userShell(int user_id, string &line){
    
    // get user resources
    int user_socket = user[user_id].socket;
    vector<array<int, 2>> P; // different clients don’t execute commands at the same time, thus no need to store ordinary pipes

    if(line.empty()){
        return;
    }

    if(line == "exit"){

        // logout message (broadcasting)
        string logout_message = "*** User '" + user[user_id].username + "' left. ***";
        for(int i = 1; i <= MAX_USER_NUM; i++){
            if(user[i].active && i != user_id){ // do not broadcast to itself
                dprintf(user[i].socket, "%s\n", logout_message.c_str());
            }
        }
        cout << "[*] User " << user[user_id].id << ": " << user[user_id].username << " logout" << endl; // debug

        // release resources from user
        close(user_socket);
        removeUserPipe(user_id);
        user[user_id].active = false;
        FD_CLR(user_socket, &master_fdset);

        return;
    }
    
    string args;
    string first_args;
    bool first = true;
    CMD command;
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

                for(int i = 0; i < user[user_id].num_pipes.size(); i++){
                    if(user[user_id].num_pipes[i].count == 1){ // i.e. ls |1 cat | cat
                        command.pipein = true;
                        command.in = user[user_id].num_pipes[i].P;
                        command.numpipein = true;
                        user[user_id].num_pipes[i].count = 0;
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

                    updateNumPipes(user[user_id].num_pipes, command);
                    clearNumPipes(user[user_id].num_pipes);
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

                updateNumPipes(user[user_id].num_pipes, command, num);

                // execute command immediately
                executeCommand(command, user_id, line);
                clearCommand(command);
                continue;
            }
        }
        command.args.push_back(args);
    }

    if(command.args.empty()){ // i.e. redirect or end with numpipe
        return;
    }

    if(!P.empty()){
        command.pipein = true;
        command.in = P.back();
    }

    updateNumPipes(user[user_id].num_pipes, command);
    clearNumPipes(user[user_id].num_pipes);
    executeCommand(command, user_id, line);
    clearCommand(command);
    P.clear();

    // wait for all child finish
    while(wait(NULL) != -1 || errno != ECHILD);
}

void handleUserInput(int user_id){
    int user_socket = user[user_id].socket;

    // initialize buffer
    char buffer[MAX_BUFFER_SIZE];
    memset(buffer, 0, sizeof(buffer));

    // read from user
    int bytes_read = recv(user_socket, buffer, sizeof(buffer) - 1, 0);

    // check if user logout
    if(bytes_read <= 0){

        // logout message (broadcasting)
        string logout_message = "*** User '" + user[user_id].username + "' left. ***";
        broadcastMessage(logout_message);
        cout << "[*] User " << user[user_id].id << ": " << user[user_id].username << " logout" << endl; // debug
        
        // release resources from user
        close(user_socket);
        removeUserPipe(user_id);
        FD_CLR(user_socket, &master_fdset);
        user[user_id].active = false;
        return;
    }

    // get input from buffer and split into lines 
    string input(buffer);
    stringstream ss(input);
    string line;

    while(getline(ss, line)){

        // get rid of carriage return
        if(!line.empty() && line.back() == '\r'){
            line.pop_back();
        }
        
        // send line into user shell
        userShell(user_id, line);
        if(user[user_id].active){
            dprintf(user_socket, "%% ");
        }
    }

}

int main(int argc, char *argv[]){
    if(argc != 2){
        cerr << "Usage: " << argv[0] << " <port>" << endl;
        exit(0);
    }
    
    signal(SIGCHLD, handler); // cleanup zombie processes
    int port = atoi(argv[1]);
    int server_socket, client_socket;
    struct sockaddr_in server_addr, client_addr;
    socklen_t client_len = sizeof(client_addr);
    
    // create socket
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
    
    // listen for connections
    if(listen(server_socket, 1) < 0){
        cerr << "Error listening: " << strerror(errno) << endl;
        exit(1);
    }
    
    cout << "[*] Server started on port " << port << ". Waiting for client connection..." << endl; // debug
    
    // initialize master_fdset
    FD_ZERO(&master_fdset);
    FD_SET(server_socket, &master_fdset);
    max_fd = server_socket;

    while(true){
        // copy of master_fdset
        fd_set read_fds = master_fdset;

        // use select() to wait for sockets
        if(select(max_fd + 1, &read_fds, NULL, NULL, NULL) < 0){
            if(errno == EINTR){ // interrupt occured
                continue;
            }
            cerr << "Select error: " << strerror(errno) << endl;
            exit(0);
        }

        if(FD_ISSET(server_socket, &read_fds)){
            // check for new conections
            int client_socket = accept(server_socket, (struct sockaddr*)&client_addr, &client_len);
            if(client_socket < 0){
                cerr << "Error accepting conneciton: " << strerror(errno) << endl;
                continue;
            }
            
            // close client socket after exec()
            fcntl(client_socket, F_SETFD, FD_CLOEXEC); 

            // set client_socket to non-blocking mode
            int flag = fcntl(client_socket, F_GETFL, 0);
            fcntl(client_socket, F_SETFL, flag | O_NONBLOCK);
            cout << "[*] New client connected from " << inet_ntoa(client_addr.sin_addr) << ":" << ntohs(client_addr.sin_port) << endl; // debug
        
            // initialize client_socket
            initUser(client_socket, client_addr);
        }

        // check clients for data
        for(int i = 1; i <= MAX_USER_NUM; i++){
            if(user[i].active && FD_ISSET(user[i].socket, &read_fds)){
                handleUserInput(i);
            }
        }
    }
    
    close(server_socket);
    return 0;
}