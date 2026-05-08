#include <iostream>
#include <vector>
#include <string>
#include <shared_mutex>
#include <mutex>
#include <fstream>
#include <sstream>
#include <thread>

// State markers for Open Addressing
enum class SlotState { EMPTY, OCCUPIED, TOMBSTONE };

// Memory Optimized Layout: Ordered from largest to smallest to prevent 
// the compiler from adding wasted padding bytes.
struct HashNode {
    std::string key;
    std::string value;
    size_t psl;       // Probe Sequence Length
    SlotState state;  // 1-byte enum at the end
};

class HighPerformanceKVStore {
private:
    std::vector<HashNode> table;
    size_t capacity;
    size_t size;
    
    // THE LOCK: mutable allows our const get() function to acquire the shared lock
    mutable std::shared_mutex rw_lock;

    // Internal insertion logic (no locks here, assumes lock is already held)
    void insert_internal(std::string key, std::string value) {
        size_t index = std::hash<std::string>{}(key) % capacity;
        HashNode current{key, value, 0, SlotState::OCCUPIED};

        while (true) {
            // Found an empty or deleted slot
            if (table[index].state == SlotState::EMPTY || table[index].state == SlotState::TOMBSTONE) {
                table[index] = current;
                size++;
                return;
            }

            // In-Place Update: Key already exists
            if (table[index].state == SlotState::OCCUPIED && table[index].key == key) {
                table[index].value = value;
                return;
            }

            // ROBIN HOOD MAGIC: Steal from the Rich!
            // If the current item is "poorer" (higher PSL) than the sitting item, swap them.
            if (current.psl > table[index].psl) {
                std::swap(current, table[index]);
            }

            // Keep probing forward
            index = (index + 1) % capacity;
            current.psl++;
        }
    }

    // Dynamic array reallocation (no locks here, called by locked insert function)
    void resize() {
        size_t old_capacity = capacity;
        std::vector<HashNode> old_table = table;
        
        capacity *= 2;
        // Re-initialize the larger array
        table.assign(capacity, {"", "", 0, SlotState::EMPTY});
        size = 0; 
        
        // Redistribute all non-deleted nodes
        for (const auto& node : old_table) {
            if (node.state == SlotState::OCCUPIED) {
                insert_internal(node.key, node.value);
            }
        }
    }

public:
    HighPerformanceKVStore(size_t cap = 8) : capacity(cap), size(0) {
        table.assign(capacity, {"", "", 0, SlotState::EMPTY});
    }

    // ==========================================
    // THE READER: std::shared_lock
    // Multiple threads can run this at the same time.
    // ==========================================
    bool get(const std::string& key, std::string& out_value) const {
        std::shared_lock<std::shared_mutex> lock(rw_lock);

        size_t index = std::hash<std::string>{}(key) % capacity;
        size_t dist = 0;

        while (true) {
            // EARLY EXIT: Stop if slot is empty or we've probed further than the sitting element's PSL
            if (table[index].state == SlotState::EMPTY || dist > table[index].psl) {
                return false; 
            }
            
            // Match found
            if (table[index].state == SlotState::OCCUPIED && table[index].key == key) {
                out_value = table[index].value;
                return true;
            }
            
            index = (index + 1) % capacity;
            dist++;
        }
    }

    // ==========================================
    // THE WRITER: std::unique_lock
    // Only one thread can run this. Blocks new readers.
    // ==========================================
    void insert(const std::string& key, const std::string& value) {
        std::unique_lock<std::shared_mutex> lock(rw_lock);

        // Strict Load Factor constraint for Open Addressing
        if (size >= capacity * 0.6) {
            resize(); 
        }
        insert_internal(key, value);
    }

    // ==========================================
    // THE DELETER: std::unique_lock
    // Only one thread can run this.
    // ==========================================
    void remove(const std::string& key) {
        std::unique_lock<std::shared_mutex> lock(rw_lock);

        size_t index = std::hash<std::string>{}(key) % capacity;
        size_t dist = 0;

        while (true) {
            // EARLY EXIT
            if (table[index].state == SlotState::EMPTY || dist > table[index].psl) {
                return; // Key doesn't exist
            }
            
            // Apply Tombstone
            if (table[index].state == SlotState::OCCUPIED && table[index].key == key) {
                table[index].state = SlotState::TOMBSTONE;
                size--;
                return;
            }
            
            index = (index + 1) % capacity;
            dist++;
        }
    }
};

// ==========================================
// THREAD-SAFE FILE I/O WORKER
// ==========================================
void processFileWorkload(HighPerformanceKVStore& kv, const std::string& input_file, const std::string& output_file) {
    std::ifstream infile(input_file);
    std::ofstream outfile(output_file, std::ios::app); // Append mode so threads don't overwrite each other

    // Simple mutex just to prevent threads from mangling the text in the output file
    static std::mutex file_mutex; 

    if (!infile.is_open()) {
        std::lock_guard<std::mutex> lock(file_mutex);
        outfile << "ERROR: Cannot open " << input_file << "\n";
        return;
    }

    std::string line, command, key, value;
    while (std::getline(infile, line)) {
        if (line.empty()) continue;
        
        std::stringstream ss(line);
        ss >> command >> key;

        if (command == "INSERT") {
            ss >> value;
            kv.insert(key, value);
            
            std::lock_guard<std::mutex> lock(file_mutex);
            outfile << "[INSERT] " << key << " -> " << value << "\n";
            
        } else if (command == "GET") {
            std::string result;
            bool found = kv.get(key, result);
            
            std::lock_guard<std::mutex> lock(file_mutex);
            if (found) {
                outfile << "[GET] " << key << " -> " << result << "\n";
            } else {
                outfile << "[GET] " << key << " -> (NOT FOUND)\n";
            }
            
        } else if (command == "DELETE") {
            kv.remove(key);
            
            std::lock_guard<std::mutex> lock(file_mutex);
            outfile << "[DELETE] " << key << "\n";
        }
    }
}

int main() {
    HighPerformanceKVStore store(8); // Start with a small capacity to trigger resizes

    std::cout << "Starting Multi-Threaded Engine...\n";

    // Simulating multiple concurrent clients hitting the database
    // Ensure you have a 'robin_hood_ip.txt' file in your directory
    std::thread client_1(processFileWorkload, std::ref(store), "robin_hood_ip.txt", "robin_hood_op.txt");
    std::thread client_2(processFileWorkload, std::ref(store), "robin_hood_ip.txt", "robin_hood_op.txt");
    std::thread client_3(processFileWorkload, std::ref(store), "robin_hood_ip.txt", "robin_hood_op.txt");

    client_1.join();
    client_2.join();
    client_3.join();

    std::cout << "Workload completed. Check robin_hood_op.txt for results!\n";
    return 0;
}