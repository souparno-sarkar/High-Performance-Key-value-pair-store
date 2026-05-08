#include <iostream>
#include <vector>
#include <string>
#include <shared_mutex>
#include <mutex>
#include <fstream>
#include <sstream>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <cstring>
#include <algorithm>

// ---------------------------------------------------------
// 1. Memory Aligned Hash Node
// ---------------------------------------------------------
enum class SlotState : uint8_t { EMPTY, OCCUPIED, TOMBSTONE };

struct HashNode {
    std::string key;
    std::string value;
    size_t psl;
    SlotState state;
};

// ---------------------------------------------------------
// 2. The Robin Hood Engine (Thread-Safe)
// ---------------------------------------------------------
class RobinHoodDatabase {
private:
    std::vector<HashNode> table;
    size_t capacity;
    size_t size;
    const double MAX_LOAD_FACTOR = 0.6;
    
    // The Read-Write Lock
    mutable std::shared_mutex rw_lock;

    size_t hashFunction(const std::string& key) const {
        return std::hash<std::string>{}(key) % capacity;
    }

    void resize() {
        // Inherits the unique_lock from insert() to prevent deadlocks
        std::vector<HashNode> old_table = table;
        capacity *= 2;
        table.assign(capacity, {"", "", 0, SlotState::EMPTY});
        size = 0;

        for (const auto& node : old_table) {
            if (node.state == SlotState::OCCUPIED) {
                insert_internal(node.key, node.value); 
            }
        }
    }

    void insert_internal(std::string key, std::string value) {
        if ((double)(size + 1) / capacity >= MAX_LOAD_FACTOR) {
            resize();
        }

        size_t index = hashFunction(key);
        HashNode new_node{key, value, 0, SlotState::OCCUPIED};

        while (true) {
            if (table[index].state == SlotState::EMPTY || table[index].state == SlotState::TOMBSTONE) {
                table[index] = new_node;
                size++;
                return;
            }
            if (table[index].key == key) {
                table[index].value = value; 
                return;
            }
            if (new_node.psl > table[index].psl) {
                std::swap(new_node, table[index]);
            }
            index = (index + 1) % capacity;
            new_node.psl++;
        }
    }

public:
    RobinHoodDatabase(size_t cap = 8) : capacity(cap), size(0) {
        table.assign(capacity, {"", "", 0, SlotState::EMPTY});
    }

    std::string insert(const std::string& key, const std::string& value) {
        std::unique_lock<std::shared_mutex> lock(rw_lock); // WRITER LOCK
        insert_internal(key, value);
        return "SUCCESS: Inserted " + key + "\n";
    }

    std::string get(const std::string& key) const {
        std::shared_lock<std::shared_mutex> lock(rw_lock); // READER LOCK
        size_t index = hashFunction(key);
        size_t search_dist = 0;

        while (table[index].state != SlotState::EMPTY) {
            if (search_dist > table[index].psl) {
                break; // Early Exit Optimization
            }
            if (table[index].state == SlotState::OCCUPIED && table[index].key == key) {
                return "FOUND: " + table[index].value + "\n";
            }
            index = (index + 1) % capacity;
            search_dist++;
        }
        return "ERROR: Key not found\n";
    }
    
    std::string remove(const std::string& key) {
        std::unique_lock<std::shared_mutex> lock(rw_lock); // WRITER LOCK
        size_t index = hashFunction(key);
        size_t search_dist = 0;

        while (table[index].state != SlotState::EMPTY) {
            if (search_dist > table[index].psl) break;
            
            if (table[index].state == SlotState::OCCUPIED && table[index].key == key) {
                table[index].state = SlotState::TOMBSTONE;
                size--;
                return "SUCCESS: Deleted " + key + "\n";
            }
            index = (index + 1) % capacity;
            search_dist++;
        }
        return "ERROR: Key not found for deletion\n";
    }
};

// Global Database Instance
RobinHoodDatabase db;

// ---------------------------------------------------------
// 3. Robust Chunk & Newline Parsing
// ---------------------------------------------------------
std::string processDatabaseChunk(const std::string& chunkStr) {
    std::stringstream ss(chunkStr);
    std::string line;
    std::string batch_results = ""; 

    // std::getline handles the \n perfectly
    while (std::getline(ss, line)) {
        // FIX: Strip hidden Windows carriage returns (\r) so they don't corrupt the data
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        
        // Skip purely empty lines
        if (line.empty()) continue; 

        std::stringstream line_ss(line);
        std::string operation, key, value;
        line_ss >> operation >> key;

        if (operation == "INSERT") {
            // FIX: Use getline to grab the REST of the line as the value (supports spaces in names)
            std::getline(line_ss >> std::ws, value); 
            batch_results += db.insert(key, value);
        } else if (operation == "GET") {
            batch_results += db.get(key);
        } else if (operation == "DELETE") {
            batch_results += db.remove(key);
        } else {
            batch_results += "ERROR: Invalid command -> " + line + "\n";
        }
    }

    // Write the ENTIRE batch result to our log file at once
    std::ofstream op_file("robin_hood_op.txt");
    if (op_file.is_open()) {
        op_file << batch_results;
        op_file.close();
    }
    
    return batch_results;
}

// ---------------------------------------------------------
// 4. The Continuous Network Server Loop
// ---------------------------------------------------------
int main() {
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in address;
    int port = 8088;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    address.sin_port = htons(port);

    bind(server_fd, (struct sockaddr*)&address, sizeof(address));
    listen(server_fd, 3);
    std::cout << "Engine Listening continuously on port " << port << "..." << std::endl;

    while (true) {
        struct sockaddr_in client_address;
        socklen_t client_addr_len = sizeof(client_address);
        
        int client_socket = accept(server_fd, (struct sockaddr*)&client_address, &client_addr_len);
        if (client_socket < 0) continue;

        std::string client_payload = "";
        char buffer[4096] = {0}; 

        // Read continuously until the chunk is fully received
        int bytes_read;
        while ((bytes_read = read(client_socket, buffer, sizeof(buffer) - 1)) > 0) {
            client_payload.append(buffer, bytes_read);
            
            // If the buffer isn't completely full, we've likely hit the end of the chunk
            if (bytes_read < sizeof(buffer) - 1) {
                break; 
            }
            memset(buffer, 0, sizeof(buffer)); 
        }
        
        if (!client_payload.empty()) {
            // 1. Save ENTIRE chunk directly to input text file
            std::ofstream ip_file("robin_hood_ip.txt");
            if (ip_file.is_open()) {
                ip_file << client_payload;
                ip_file.close();
            }

            // 2. Trigger the engine to process EVERY line in the chunk
            std::string final_output = processDatabaseChunk(client_payload);

            // 3. Print the massive result chunk back to the client
            write(client_socket, final_output.c_str(), final_output.length());
        }

        close(client_socket);
    }

    close(server_fd);
    return 0;
}