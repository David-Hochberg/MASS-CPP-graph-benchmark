// Place-based label propagation program
// Laziness factor: 0.25
// Tie-breaking method: random choice

#include "MASS.h"
#include "Place.h"
#include "Places.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace std;

namespace
{
    // Get this thread's RNG
    std::mt19937 &threadRandom()
    {
        thread_local std::mt19937 rng(
            static_cast<unsigned>(
                std::chrono::high_resolution_clock::now().time_since_epoch().count()) ^
            static_cast<unsigned>(
                std::hash<std::thread::id>{}(std::this_thread::get_id())));
        return rng;
    }
}

enum PlaceFunction
{
    registerLocalPlace = 0,
    initializePlace = 1,
    sendInitialState = 2,
    buildInitialState = 3,
    propagate = 4,
    receiveNeighborMessage = 5,
    collectOutput = 6,
    flushOutput = 7,
    printNeighbors = 8
};

#if defined(BUILD_PLACE)

class Vertex : public Place
{
public:
    // Constructure for vertex creation
    explicit Vertex(void *argument) : Place(argument)
    {
        std::call_once(pathInitFlag, [argument]()
                       {
        // Save the path to the graph file
            const char* path = static_cast<const char*>(argument);
            graphPath = (path == nullptr) ? "" : path; });
    }

    ~Vertex()
    {
        delete static_cast<std::pair<int, int> *>(outMessage);
        outMessage = nullptr;
    }

    // MASS calls this method when the driver broadcasts a function ID
    void *callMethod(int functionId, void *argument) override
    {
        if (functionId == registerLocalPlace)
        {
            registerPlace();
        }
        else if (functionId == initializePlace)
        {
            initialize();
        }
        else if (functionId == sendInitialState)
        {
            deleteLocalPartition();            // Once initialize is done, partition no longer needed
            sendLabelUpdateMessage(-1, label); // Broadcast initial label state
        }
        else if (functionId == buildInitialState)
        {
            // Read messages to incomingNeighbors
            const auto *message =
                static_cast<const std::pair<int, int> *>(argument);
            if (message != nullptr)
            {
                lock_guard<mutex> lock(placeMutex);
                incomingNeighbors[message->second]++; // Increment the count for that label
            }
            return new int(0);
        }
        else if (functionId == propagate)
        {
            // Determines whether to change my label, sends messages if it does
            if (!needsToUpdate || incomingNeighbors.empty())
            {
                sendLabelUpdateMessage(-1, -1);
                return new char(0);
            }
            needsToUpdate = false;

            // Laziness factor of 0.25
            auto &random = threadRandom();
            thread_local std::bernoulli_distribution lazy(0.25);
            if (lazy(random))
            {
                sendLabelUpdateMessage(-1, -1);
                return new char(0);
            }

            // Find the most common incoming label
            int oldLabel = label;
            int maxCount = -1;
            thread_local vector<int> topLabels;
            topLabels.clear();          // Clear from previous round
            topLabels.push_back(label); // Add my the place's current label
            for (const auto &[candidateLabel, count] : incomingNeighbors)
            {
                if (count <= 0)
                {
                    continue;
                }
                if (count > maxCount)
                {
                    maxCount = count;
                    topLabels.clear();
                    topLabels.push_back(candidateLabel);
                }
                else if (count == maxCount)
                {
                    topLabels.push_back(candidateLabel);
                }
            }
            if (topLabels.empty())
            {
                sendLabelUpdateMessage(-1, -1);
                return new char(0);
            }

            // Change to the top label (break ties randomly)
            std::uniform_int_distribution<size_t> choose(0, topLabels.size() - 1);
            label = topLabels[choose(random)];

            // Send nothing if my label stayed the same
            if (oldLabel == label)
            {
                sendLabelUpdateMessage(-1, -1);
                return new char(0);
            }

            // Send my old and new value to all neighbors
            sendLabelUpdateMessage(oldLabel, label);
            return new char(1); // Return 1 to mark change
        }
        else if (functionId == receiveNeighborMessage)
        {
            // Read messages and update my incoming neighbor list accordingly
            const auto *message = static_cast<const std::pair<int, int> *>(argument);
            if (message != nullptr && message->first != -1 && message->first != message->second)
            {
                lock_guard<mutex> lock(placeMutex);
                needsToUpdate = true;
                incomingNeighbors[message->second]++; // Increment second
                // Decrement first and remove if empty
                auto it = incomingNeighbors.find(message->first);
                if (it != incomingNeighbors.end() && --it->second <= 0)
                {
                    incomingNeighbors.erase(it);
                }
            }
            return new int(0);
        }
        else if (functionId == collectOutput)
        {
            collectOutput_();
        }
        else if (functionId == flushOutput)
        {
            flushOutput_();
        }
        else if (functionId == printNeighbors)
        {
            printNeighbors_();
        }
        return nullptr;
    }

private:
    inline static std::string graphPath;
    inline static std::once_flag pathInitFlag;
    int myId = -1;
    int label = -1;
    bool needsToUpdate = true;
    vector<int> neighbors;                     // My list of outgoing neighbors
    unordered_map<int, int> incomingNeighbors; // My counter of the labels of incoming neighbors
    mutex placeMutex;

    // For outputting propagation result efficiently
    inline static std::mutex outMutex;
    inline static std::string nodeOutputBuffer;

    // Sends a message that signals a change in labels
    void sendLabelUpdateMessage(int oldLabel, int newLabel)
    {
        *static_cast<std::pair<int, int> *>(outMessage) = {oldLabel, newLabel};
    }

    // Get the output from each place
    void collectOutput_()
    {
        std::ostringstream oss;
        // Format whatever per-place output you want stored:
        oss << "place #" << myId << ", label: " << label << "\n";
        std::string line = oss.str();

        std::lock_guard<std::mutex> lock(outMutex);
        nodeOutputBuffer += line;
    }

    // Put the label output into a file in local folder
    static void flushOutput_()
    {
        static std::once_flag flushed;
        std::call_once(flushed, []()
                       {
                           // Use MASS_base::myPid (rank ID) so each machine writes its own unique file
                           std::string filename = "output/rank_" + std::to_string(MASS_base::myPid) + ".txt";
                           std::ofstream out(filename, std::ios::binary);
                           if (out)
                           {
                               out.write(nodeOutputBuffer.data(), static_cast<std::streamsize>(nodeOutputBuffer.size()));
                               out.close();
                           }
                           else
                           {
                               std::cerr << "Failed to open " << filename << "\n";
                           }
                           std::string().swap(nodeOutputBuffer); // Free buffer RAM immediately
                       });
    }

    void printInfo_()
    {
        ostringstream result;
        result << "place " << myId << ", label " << label;
        MASS_base::log(result.str());
    }

    void printNeighbors_()
    {
        ostringstream result;
        result << "place " << myId << ", label " << label
               << ", neighbors: (";
        for (const auto &neighbor : neighbors)
        {
            result << neighbor << ", ";
        }
        result << ")";
        MASS_base::log(result.str());
    }

    // Compact the raw graph IDs and load this place's adjacency list.
    void initialize()
    {
        if (!neighbors.empty() || index.empty() || graphPath.empty())
        {
            return;
        }
        myId = index[0];
        label = myId;

        outMessage = new std::pair<int, int>{-1, -1};
        outMessage_size = sizeof(std::pair<int, int>);
        inMessage_size = sizeof(int);

        // Get my adjacency list from local partition
        const auto &part = getLocalPartition(graphPath);
        const auto it = part.adjacency.find(myId);
        if (it != part.adjacency.end())
        {
            neighbors.reserve(it->second.size());
            for (int dest : it->second)
            {
                neighbors.push_back(dest);
            }
        }
        // Sort neighbors and remove duplicates
        sort(neighbors.begin(), neighbors.end());
        neighbors.erase(std::unique(neighbors.begin(), neighbors.end()), neighbors.end());
        neighbors.shrink_to_fit();

        // Add all my neighbors as an official neighbor
        for (int destination : neighbors)
        {
            int offset = destination - myId;
            addNeighbor(&offset, 1);
        }
    }

    // A partition containing only graph data for this computing node
    struct LocalPartition
    {
        mutex regMutex;
        unordered_set<int> localIds;
        unordered_map<int, vector<int>> adjacency;
        once_flag loaded;
    };

    // Delete the local partition from ram
    static void deleteLocalPartition()
    {
        static std::once_flag freed;
        std::call_once(freed, []()
                       {
            auto& part = partitionState();
            std::unordered_set<int>().swap(part.localIds);
            std::unordered_map<int, std::vector<int>>().swap(part.adjacency); });
    }

    // Get the local partition
    static LocalPartition &partitionState()
    {
        static LocalPartition part;
        return part;
    }

    // Add my id to the local partition
    void registerPlace()
    {
        if (index.empty())
            return;
        LocalPartition &part = partitionState();
        lock_guard<std::mutex> lock(part.regMutex);
        part.localIds.insert(index[0]);
    }

    // Gets only the nodes in the graph file that this machine is handling
    // (still iterates the entire graph and saves all place IDs to RAM
    // but only saves edges of places on this machine)
    static const LocalPartition &getLocalPartition(const std::string &graphPath)
    {
        auto &part = partitionState();
        std::call_once(part.loaded, [&]()
                       {
            std::ifstream input(graphPath);
            if (!input) {
                cerr << "Failed to open graph: " << graphPath << "\n";
                return;
            }

            // Pass 1: Collect unique vertex IDs (no edges stored in RAM)
            vector<int> rawVertices;
            string line;
            while (std::getline(input, line)) {
                // Tokenize line without istringstream
                const char* p = line.c_str();
                char* end = nullptr;
                long src = std::strtol(p, &end, 10);
                if (end == p || src < 0) continue;
                p = end;
                long deg = std::strtol(p, &end, 10);
                if (end == p || deg < 0) continue;
                p = end;
                rawVertices.push_back(src); // Add starting node to rawVertices
                for (long i = 0; i < deg; ++i) {
                    long dst = std::strtol(p, &end, 10);
                    if (end == p) break;
                    p = end;
                    if (dst >= 0) {
                        rawVertices.push_back(dst); // Add edge destination node to rawVertices
                    }
                }
            }
            // Sort and remove duplicates
            std::sort(rawVertices.begin(), rawVertices.end());
            rawVertices.erase(std::unique(rawVertices.begin(), rawVertices.end()), rawVertices.end());

            // Using rawVertices indexes make a reverse map of raw ID to compact ID
            auto rawToCompact = [&rawVertices](int rawId) -> int {
                return static_cast<int>(
                    std::lower_bound(rawVertices.begin(), rawVertices.end(), rawId) - rawVertices.begin());
            };

            // Pass 2: Stream file again and store edges ONLY for part.localIds
            input.clear();
            input.seekg(0);
            while (std::getline(input, line)) {
                // Tokenize line without istringstream
                const char* p = line.c_str();
                char* end = nullptr;
                long src = std::strtol(p, &end, 10);
                if (end == p || src < 0) continue;
                p = end;
                long deg = std::strtol(p, &end, 10);
                if (end == p || deg < 0) continue;
                p = end;
                // Get the compact ID
                int u = rawToCompact(src);
                if (part.localIds.find(u) == part.localIds.end()) {
                    continue; // Belongs to another machine, never stored in RAM
                }
                auto& edges = part.adjacency[u];
                edges.reserve(deg);
                for (long i = 0; i < deg; ++i) {
                    long dst = std::strtol(p, &end, 10);
                    if (end == p) break;
                    p = end;
                    if (dst >= 0) {
                        edges.push_back(rawToCompact(dst)); // Add destination to edges
                    }
                }
            } });
        return part;
    }
};

// Factory functions used when MASS loads the Vertex shared library.
extern "C" Place *instantiate(void *argument)
{
    return new Vertex(argument);
}

extern "C" void destroy(Place *object)
{
    delete object;
}

#elif defined(BUILD_MAIN)

int main(int argc, char *argv[])
{
    // Expect MASS connection settings plus the graph input path.
    if (argc != 8)
    {
        cerr << "usage: ./main username password machinefile port "
                "nProc nThr graph-input.txt\n";
        return 1;
    }

    // Open the adjacency list graph file.
    const string graphPath = argv[7];
    ifstream graphInput(graphPath);
    if (!graphInput)
    {
        cerr << "cannot open graph input: " << graphPath << '\n';
        return 1;
    }

    // Find how many vertex Places must be created.
    vector<int> rawVertices;
    string line;
    while (getline(graphInput, line))
    {
        // Tokenize line without istringstream
        const char *p = line.c_str();
        char *end = nullptr;
        long src = std::strtol(p, &end, 10);
        if (end == p || src < 0)
            continue;
        p = end;
        long deg = std::strtol(p, &end, 10);
        if (end == p || deg < 0)
            continue;
        p = end;
        rawVertices.push_back(src); // Add starting node to rawVertices
        for (long i = 0; i < deg; ++i)
        {
            long dst = std::strtol(p, &end, 10);
            if (end == p)
                break;
            p = end;
            if (dst >= 0)
            {
                rawVertices.push_back(dst); // Add edge destination node to rawVertices
            }
        }
    }
    // Sort, remove duplicates, and get vertex count
    std::sort(rawVertices.begin(), rawVertices.end());
    rawVertices.erase(std::unique(rawVertices.begin(), rawVertices.end()), rawVertices.end());
    const int vertexCount = static_cast<int>(rawVertices.size());

    // An empty graph needs no MASS workers.
    if (vertexCount == 0)
    {
        cout << "The graph has no nodes\n";
        return 0;
    }

    // Convert command args to MASS args and start MASS
    char *massArguments[4] = {argv[1], argv[2], argv[3], argv[4]};
    const int processCount = atoi(argv[5]);
    const int threadCount = atoi(argv[6]);
    MASS::init(massArguments, processCount, threadCount);

    // Create one Place per graph vertex
    std::vector<char> paddedGraphPath(graphPath.begin(), graphPath.end());
    paddedGraphPath.resize(graphPath.size() + 16, '\0');
    Places *vertices = new Places(
        1, "Vertex", paddedGraphPath.data(),
        static_cast<int>(paddedGraphPath.size()), 1, vertexCount);

    vertices->callAll(registerLocalPlace);
    vertices->callAll(initializePlace);

    // Post-initialization program logic starts here

    // Build the initial incoming adjacency list
    vertices->callAll(sendInitialState);
    vertices->exchangeAll(1, buildInitialState);

    // Run the label propagation cycle until no more changes
    bool changed = true;
    int iterations = 0;
    while (changed)
    {
        iterations++;
        char *changes = static_cast<char *>(vertices->callAll(propagate, nullptr, 0, sizeof(char)));

        if (changes == nullptr)
        {
            cerr << "propagation failed on iteration " << iterations << "\n";
            break;
        }

        // If no nodes have changed then stop propagating
        changed = false;
        for (int i = 0; i < vertexCount; ++i)
        {
            if (changes[i] != 0)
            {
                changed = true;
                break;
            }
        }

        // Only read neighbor's messages if a node has changed
        if (changed)
        {
            vertices->exchangeAll(1, receiveNeighborMessage);
        }

        delete[] changes;
    }

    cout << "\nFinal results:\n";
    std::filesystem::create_directories("output");
    vertices->callAll(collectOutput);
    vertices->callAll(flushOutput);
    cout << "Finished in " << iterations << " supersteps\n";

    delete vertices;
    MASS::finish();
}

#endif