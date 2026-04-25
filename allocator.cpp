#include "allocator.hpp"
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cmath>

// Helper function to find the most significant bit (MSB)
static inline int fls(std::size_t x) {
    if (x == 0) return -1;
    int msb = 0;
    while (x > 1) {
        x >>= 1;
        msb++;
    }
    return msb;
}

// Helper function to find the least significant bit (LSB) set
static inline int ffs(std::uint32_t x) {
    if (x == 0) return -1;
    int lsb = 0;
    while ((x & 1) == 0) {
        x >>= 1;
        lsb++;
    }
    return lsb;
}

static inline int ffs16(std::uint16_t x) {
    if (x == 0) return -1;
    int lsb = 0;
    while ((x & 1) == 0) {
        x >>= 1;
        lsb++;
    }
    return lsb;
}

TLSFAllocator::TLSFAllocator(std::size_t memoryPoolSize) 
    : memoryPool(nullptr), poolSize(memoryPoolSize) {
    initializeMemoryPool(memoryPoolSize);
}

TLSFAllocator::~TLSFAllocator() {
    if (memoryPool) {
        std::free(memoryPool);
    }
}

void TLSFAllocator::initializeMemoryPool(std::size_t size) {
    // Allocate memory pool
    memoryPool = std::malloc(size);
    if (!memoryPool) {
        return;
    }
    
    // Initialize TLSF index structure
    index.fliBitmap = 0;
    for (int i = 0; i < FLI_SIZE; i++) {
        index.sliBitmaps[i] = 0;
        for (int j = 0; j < SLI_SIZE; j++) {
            index.freeLists[i][j] = nullptr;
        }
    }
    
    // Create initial free block
    FreeBlock* initialBlock = reinterpret_cast<FreeBlock*>(memoryPool);
    initialBlock->data = memoryPool;
    initialBlock->size = size;
    initialBlock->isFree = true;
    initialBlock->prevPhysBlock = nullptr;
    initialBlock->nextPhysBlock = nullptr;
    initialBlock->prevFree = nullptr;
    initialBlock->nextFree = nullptr;
    
    // Insert the initial block into free list
    insertFreeBlock(initialBlock);
}

void TLSFAllocator::mappingFunction(std::size_t size, int& fli, int& sli) {
    if (size == 0) {
        fli = 0;
        sli = 0;
        return;
    }
    
    // FLI = floor(log2(size))
    fli = fls(size);
    
    // Ensure fli is within bounds
    if (fli >= FLI_SIZE) {
        fli = FLI_SIZE - 1;
    }
    
    // Calculate SLI
    std::size_t range = 1ULL << fli;
    int divisions = std::min(static_cast<int>(range), SLI_SIZE);
    
    if (divisions > 0) {
        std::size_t step = range / divisions;
        if (step > 0) {
            sli = static_cast<int>((size - range) / step);
        } else {
            sli = 0;
        }
    } else {
        sli = 0;
    }
    
    // Ensure sli is within bounds
    if (sli >= SLI_SIZE) {
        sli = SLI_SIZE - 1;
    }
    if (sli < 0) {
        sli = 0;
    }
}

void TLSFAllocator::insertFreeBlock(FreeBlock* block) {
    int fli, sli;
    mappingFunction(block->size, fli, sli);
    
    // Insert at the head of the list
    block->nextFree = index.freeLists[fli][sli];
    block->prevFree = nullptr;
    
    if (index.freeLists[fli][sli]) {
        index.freeLists[fli][sli]->prevFree = block;
    }
    
    index.freeLists[fli][sli] = block;
    
    // Update bitmaps
    index.fliBitmap |= (1U << fli);
    index.sliBitmaps[fli] |= (1U << sli);
}

void TLSFAllocator::removeFreeBlock(FreeBlock* block) {
    int fli, sli;
    mappingFunction(block->size, fli, sli);
    
    // Remove from the linked list
    if (block->prevFree) {
        block->prevFree->nextFree = block->nextFree;
    } else {
        index.freeLists[fli][sli] = block->nextFree;
    }
    
    if (block->nextFree) {
        block->nextFree->prevFree = block->prevFree;
    }
    
    // Update bitmaps if the list is now empty
    if (index.freeLists[fli][sli] == nullptr) {
        index.sliBitmaps[fli] &= ~(1U << sli);
        if (index.sliBitmaps[fli] == 0) {
            index.fliBitmap &= ~(1U << fli);
        }
    }
}

TLSFAllocator::FreeBlock* TLSFAllocator::findSuitableBlock(std::size_t size) {
    int fli, sli;
    mappingFunction(size, fli, sli);
    
    // Look for a block in the same second-level
    std::uint16_t sliMap = index.sliBitmaps[fli] & (~0U << sli);
    
    if (sliMap == 0) {
        // Look for a block in a higher first-level
        std::uint32_t fliMap = index.fliBitmap & (~0U << (fli + 1));
        if (fliMap == 0) {
            return nullptr; // No suitable block found
        }
        
        fli = ffs(fliMap);
        sliMap = index.sliBitmaps[fli];
    }
    
    sli = ffs16(sliMap);
    
    return index.freeLists[fli][sli];
}

void TLSFAllocator::splitBlock(FreeBlock* block, std::size_t size) {
    std::size_t remainingSize = block->size - size;
    
    // Only split if the remaining size is large enough to be useful
    if (remainingSize >= sizeof(FreeBlock)) {
        // Create a new block from the remaining space
        FreeBlock* newBlock = reinterpret_cast<FreeBlock*>(
            reinterpret_cast<char*>(block) + size
        );
        newBlock->data = reinterpret_cast<void*>(newBlock);
        newBlock->size = remainingSize;
        newBlock->isFree = true;
        newBlock->prevPhysBlock = reinterpret_cast<BlockHeader*>(block);
        newBlock->nextPhysBlock = block->nextPhysBlock;
        newBlock->prevFree = nullptr;
        newBlock->nextFree = nullptr;
        
        if (block->nextPhysBlock) {
            block->nextPhysBlock->prevPhysBlock = reinterpret_cast<BlockHeader*>(newBlock);
        }
        
        block->nextPhysBlock = reinterpret_cast<BlockHeader*>(newBlock);
        block->size = size;
        
        // Insert the new block into the free list
        insertFreeBlock(newBlock);
    }
}

void TLSFAllocator::mergeAdjacentFreeBlocks(FreeBlock* block) {
    // First, try to merge with next block
    if (block->nextPhysBlock && block->nextPhysBlock->isFree) {
        FreeBlock* nextBlock = reinterpret_cast<FreeBlock*>(block->nextPhysBlock);
        
        // Remove both blocks from free lists
        removeFreeBlock(block);
        removeFreeBlock(nextBlock);
        
        // Merge
        block->size += nextBlock->size;
        block->nextPhysBlock = nextBlock->nextPhysBlock;
        
        if (block->nextPhysBlock) {
            block->nextPhysBlock->prevPhysBlock = reinterpret_cast<BlockHeader*>(block);
        }
        
        // Re-insert the merged block
        insertFreeBlock(block);
    }
    
    // Then, try to merge with previous block
    if (block->prevPhysBlock && block->prevPhysBlock->isFree) {
        FreeBlock* prevBlock = reinterpret_cast<FreeBlock*>(block->prevPhysBlock);
        
        // Remove both blocks from free lists
        removeFreeBlock(block);
        removeFreeBlock(prevBlock);
        
        // Merge
        prevBlock->size += block->size;
        prevBlock->nextPhysBlock = block->nextPhysBlock;
        
        if (prevBlock->nextPhysBlock) {
            prevBlock->nextPhysBlock->prevPhysBlock = reinterpret_cast<BlockHeader*>(prevBlock);
        }
        
        // Re-insert the merged block
        insertFreeBlock(prevBlock);
    }
}

void* TLSFAllocator::allocate(std::size_t size) {
    if (size == 0) {
        return nullptr;
    }
    
    // Align size to include block header
    std::size_t totalSize = size + sizeof(BlockHeader);
    
    // Align to 8 bytes
    totalSize = (totalSize + 7) & ~7;
    
    // Find a suitable block
    FreeBlock* block = findSuitableBlock(totalSize);
    
    if (!block) {
        return nullptr; // No suitable block found
    }
    
    // Remove the block from the free list
    removeFreeBlock(block);
    
    // Split the block if it's too large
    splitBlock(block, totalSize);
    
    // Mark the block as allocated
    block->isFree = false;
    
    // Return pointer to the data area (after the header)
    return reinterpret_cast<char*>(block) + sizeof(BlockHeader);
}

void TLSFAllocator::deallocate(void* ptr) {
    if (!ptr) {
        return;
    }
    
    // Get the block header
    FreeBlock* block = reinterpret_cast<FreeBlock*>(
        reinterpret_cast<char*>(ptr) - sizeof(BlockHeader)
    );
    
    // Mark the block as free
    block->isFree = true;
    block->prevFree = nullptr;
    block->nextFree = nullptr;
    
    // Insert the block back into the free list
    insertFreeBlock(block);
    
    // Merge with adjacent free blocks
    mergeAdjacentFreeBlocks(block);
}

void* TLSFAllocator::getMemoryPoolStart() const {
    return memoryPool;
}

std::size_t TLSFAllocator::getMemoryPoolSize() const {
    return poolSize;
}

std::size_t TLSFAllocator::getMaxAvailableBlockSize() const {
    // Find the largest free block
    std::size_t maxSize = 0;
    
    for (int fli = FLI_SIZE - 1; fli >= 0; fli--) {
        if (index.fliBitmap & (1U << fli)) {
            for (int sli = SLI_SIZE - 1; sli >= 0; sli--) {
                if (index.sliBitmaps[fli] & (1U << sli)) {
                    FreeBlock* block = index.freeLists[fli][sli];
                    while (block) {
                        if (block->size > maxSize) {
                            maxSize = block->size;
                        }
                        block = block->nextFree;
                    }
                }
            }
        }
    }
    
    // Subtract the header size to get the usable size
    if (maxSize > sizeof(BlockHeader)) {
        return maxSize - sizeof(BlockHeader);
    }
    
    return 0;
}
