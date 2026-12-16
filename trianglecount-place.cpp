#include "MASS.h"
#include "Place.h"
#include "Places.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace std;

namespace
{
    enum PlaceFunction
    {
        registerLocalPlace = 0,
        initializePlace = 1,
        deleteLocalPartition = 2,
        sendNodeID = 3,
        receiveIncomingNode = 4,
        getIncomingCount = 5,
        sendIncomingNodes = 6,
        receiveIncomingNodeList = 7,
        countTriangles = 8,
        printInfo = 9
    };
}

#if defined(BUILD_PLACE)

class Vertex : public Place
{
public:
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
        outMessage = nullptr;
        outMessage_size = 0;
    }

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
        else if (functionId == deleteLocalPartition)
        {
            deleteLocalPartition_();
        }
        else if (functionId == sendNodeID)
        {
            sendNodeID_();
        }
        else if (functionId == receiveIncomingNode)
        {
            // Add another incoming node based on received message
            const int *msg = static_cast<const int *>(argument);
            if (msg != nullptr)
            {
                int senderId = msg[0];
                // Only add the node if senderId < myId to prevent duplicates
                if (senderId >= 0 && senderId < myId)
                {
                    // Reserve atomic lock while adding to incoming neighbors
                    while (incomingLock.test_and_set(std::memory_order_acquire))
                    {
// Make the pause it work with hyperthreading
#if defined(__x86_64__)
                        __builtin_ia32_pause();
#endif
                    }
                    incomingNeighbors.push_back(senderId);
                    incomingLock.clear(std::memory_order_release);
                }
            }
            return nullptr;
        }
        else if (functionId == getIncomingCount)
        {
            if (incomingNeighbors.size() < 0)
            {
                return new int(0);
            }
            int actualCount = static_cast<int>(incomingNeighbors.size()) - 1;
            incomingNeighbors[0] = actualCount; // The incoming list's first element is the count
            return new int(actualCount);
        }
        else if (functionId == sendIncomingNodes)
        {
            // Send this chunk of incoming neighbors as a message
            int maxIncoming = *static_cast<const int *>(argument);
            sendNodeList(maxIncoming);
        }
        else if (functionId == receiveIncomingNodeList)
        {
            // Get an incoming node list from the message and count triangles right away
            const int *msg = static_cast<const int *>(argument); // Msg will be an array
            if (msg != nullptr && msg[0] > 0)
            {
                // Iterate all nodes in the incoming message
                int count = msg[0]; // First index will always be the size
                long long hits = 0;
                for (int i = 1; i <= count; i++)
                {
                    int incoming = msg[i];
                    if (incoming < myId && neighborHash.contains(incoming))
                    {
                        // Add a triangle only if incoming's ID is less than mine
                        // and the triangle is my neighbor
                        hits++;
                    }
                }
                if (hits > 0)
                {
                    // Add hits to the atomic triangle count
                    triangleCount.fetch_add(hits, std::memory_order_relaxed);
                }
            }
            return nullptr;
        }
        else if (functionId == countTriangles)
        {
            // Before returning, free incomingNeighbors and outMessage
            std::vector<int>().swap(incomingNeighbors);
            outMessage = nullptr;
            outMessage_size = 0;
            // Return the triangle count (which is atomic)
            return new long long(triangleCount.load(std::memory_order_relaxed));
        }
        else if (functionId == printInfo)
        {
            printInfo_();
        }
        return nullptr;
    }

private:
    inline static std::string graphPath;
    inline static std::once_flag pathInitFlag;
    int myId = -1;
    unordered_set<int> neighborHash; // Hash set of outgoing neighbors
    vector<int> incomingNeighbors;
    atomic<long long> triangleCount{0};
    atomic_flag incomingLock = ATOMIC_FLAG_INIT;

    // Sends a message with one node ID
    void sendNodeID_()
    {
        // Only needs to send if has neighbors
        outMessage = &myId;
        outMessage_size = sizeof(int);
    }

    // Sends a message with a list of node IDs
    void sendNodeList(int maxIncoming)
    {
        incomingNeighbors.resize(1 + maxIncoming); // Keeps index 0 + existing elements in place
        outMessage = incomingNeighbors.data();
        outMessage_size = static_cast<int>(incomingNeighbors.size() * sizeof(int));
    }

    // Prints my node and my outgoing neighbors
    void printInfo_()
    {
        ostringstream result;
        result << "place #" << myId << ", neighbors: [";
        for (const int neighbor : neighborHash)
        {
            result << neighbor << ", ";
        }
        result << "]";
        MASS_base::log(result.str());
    }

    void initialize()
    {
        vector<int> neighbors;
        incomingNeighbors.push_back(0); // Reserve index 0 for count
        if (index.empty() || graphPath.empty())
        {
            return;
        }
        myId = index[0];    // Set my ID
        inMessage_size = 0; // Set message size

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

        // Add all my neighbors as an official neighbor and to the neighbor hash
        for (int destination : neighbors)
        {
            if (destination == myId)
            {
                continue;
            }
            neighborHash.insert(destination);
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
    static void deleteLocalPartition_()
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

            // Pass 2: Stream file again and store edges only for local nodes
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
    cout << "Counting number of vertices in " + graphPath << endl;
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
    std::vector<int>().swap(rawVertices); // Delete raw vertices

    // An graph with 2 or less nodes has no triangles
    if (vertexCount == 0)
    {
        cout << "The graph has no nodes\n";
        return 0;
    }
    if (vertexCount <= 2)
    {
        cout << "Total directed cyclic triangles: 0\n";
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
    vertices->callAll(deleteLocalPartition);

    // Post-initialization program logic starts here

    // Send each node ID along 1 edge
    vertices->callAll(sendNodeID);
    vertices->exchangeAll(1, receiveIncomingNode);

    // Find the max incoming list length across all vertices
    // This will determine the message size
    int *counts = static_cast<int *>(
        vertices->callAll(getIncomingCount, nullptr, 0, sizeof(int)));
    int maxIncoming = *std::max_element(counts, counts + vertexCount);
    delete[] counts;

    // Send node values along the second edge and gather count
    if (maxIncoming > 0)
    {
        vertices->callAll(sendIncomingNodes, &maxIncoming, sizeof(int));
        vertices->exchangeAll(1, receiveIncomingNodeList);
    }

    // Call count triangles and get the total result
    long long total = 0;
    long long *localCounts = static_cast<long long *>(
        vertices->callAll(countTriangles, nullptr, 0, sizeof(long long)));
    for (int i = 0; i < vertexCount; i++)
    {
        total += *(localCounts + i);
    }
    delete[] localCounts;

    cout << "Total directed cyclic triangles: " << total << "\n";

    delete vertices;
    MASS::finish();
}

#endif