#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mpi.h>

enum { GRID_DIMENSIONS = 2, MIN_SEQUENTIAL_PAIRS = 262144 };
typedef int Coordinates[GRID_DIMENSIONS];

static int positive_int(const char *text)
{
    char *end;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < 1 || value > INT_MAX)
        return 0;
    return (int)value;
}

static int measure_mpi(int rank, int processes, int rows, int constructions,
                       bool show_coords)
{
    Coordinates *results = NULL;
    if ((size_t)constructions <= SIZE_MAX / sizeof(*results))
        results = malloc((size_t)constructions * sizeof(*results));
    if (results == NULL) {
        fprintf(stderr, "rank %d: cannot allocate coordinate results\n", rank);
        MPI_Abort(MPI_COMM_WORLD, EXIT_FAILURE);
        return EXIT_FAILURE;
    }

    const int periods[GRID_DIMENSIONS] = {0, 0};
    int broadcast_rows = rank == 0 ? rows : 0;
    MPI_Barrier(MPI_COMM_WORLD);
    double start = MPI_Wtime();
    for (int i = 0; i < constructions; ++i) {
        MPI_Bcast(&broadcast_rows, 1, MPI_INT, 0, MPI_COMM_WORLD);
        const int dims[GRID_DIMENSIONS] = {broadcast_rows, processes / broadcast_rows};
        MPI_Comm cart;
        int cart_rank;
        MPI_Cart_create(MPI_COMM_WORLD, GRID_DIMENSIONS, dims, periods, 0, &cart);
        MPI_Comm_rank(cart, &cart_rank);
        MPI_Cart_coords(cart, cart_rank, GRID_DIMENSIONS, results[i]);
        MPI_Comm_free(&cart);
    }
    double elapsed = MPI_Wtime() - start;

    int valid = 1;
    int columns = processes / rows;
    for (int i = 0; i < constructions; ++i) {
        if (results[i][0] != rank / columns || results[i][1] != rank % columns)
            valid = 0;
    }
    int all_valid;
    MPI_Allreduce(&valid, &all_valid, 1, MPI_INT, MPI_MIN, MPI_COMM_WORLD);
    double max_elapsed;
    MPI_Reduce(&elapsed, &max_elapsed, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);

    if (all_valid && show_coords)
        printf("cart_rank %d coords: {%d, %d}\n",
               rank, results[constructions - 1][0], results[constructions - 1][1]);
    free(results);

    if (!all_valid) {
        if (rank == 0)
            fprintf(stderr, "MPI coordinates do not match row-major rank order\n");
        return EXIT_FAILURE;
    }
    if (rank == 0)
        printf("mpi_us=%.9f\n", max_elapsed * 1e6);
    return EXIT_SUCCESS;
}

static int measure_sequential(int processes, int rows, int constructions)
{
    if ((size_t)constructions > SIZE_MAX / sizeof(Coordinates) / (size_t)processes) {
        fprintf(stderr, "sequential coordinate buffer is too large\n");
        return EXIT_FAILURE;
    }
    size_t pairs = (size_t)constructions * (size_t)processes;
    Coordinates *results = malloc(pairs * sizeof(*results));
    if (results == NULL) {
        fprintf(stderr, "cannot allocate sequential coordinate results\n");
        return EXIT_FAILURE;
    }

    // Materialize every result, including earlier batches at high optimization.
    volatile Coordinates *output = results;
    size_t batches = 1 + (MIN_SEQUENTIAL_PAIRS - 1) / pairs;
    int columns = processes / rows;
    double start = MPI_Wtime();
    for (size_t batch = 0; batch < batches; ++batch) {
        size_t index = 0;
        for (int i = 0; i < constructions; ++i) {
            for (int rank = 0; rank < processes; ++rank) {
                output[index][0] = rank / columns;
                output[index][1] = rank % columns;
                ++index;
            }
        }
    }
    double elapsed = MPI_Wtime() - start;

    size_t index = 0;
    for (int i = 0; i < constructions; ++i) {
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                if (results[index][0] != row || results[index][1] != column) {
                    fprintf(stderr, "sequential coordinate check failed\n");
                    free(results);
                    return EXIT_FAILURE;
                }
                ++index;
            }
        }
    }
    free(results);
    printf("seq_us=%.9f\n", elapsed * 1e6 / (double)batches);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    MPI_Init(&argc, &argv);
    int rank;
    int world_size;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &world_size);

    bool sequential = argc == 5 && strcmp(argv[1], "seq") == 0;
    bool show_coords = argc == 5 && strcmp(argv[4], "--show-coords") == 0;
    bool parallel = (argc == 4 || show_coords) && strcmp(argv[1], "mpi") == 0;
    int result = EXIT_FAILURE;
    if (sequential || parallel) {
        int processes = sequential ? positive_int(argv[2]) : world_size;
        int rows = positive_int(argv[sequential ? 3 : 2]);
        int constructions = positive_int(argv[sequential ? 4 : 3]);
        if (rows < 2 || processes < rows || processes % rows != 0 || constructions == 0) {
            if (rank == 0)
                fprintf(stderr, "expected K >= N > 1, K divisible by N, and L >= 1\n");
        } else if (sequential && world_size != 1) {
            if (rank == 0)
                fprintf(stderr, "the sequential benchmark requires one MPI process\n");
        } else if (sequential) {
            result = measure_sequential(processes, rows, constructions);
        } else {
            result = measure_mpi(rank, processes, rows, constructions, show_coords);
        }
    } else if (rank == 0) {
        fprintf(stderr, "Usage: %s mpi N L [--show-coords]\n"
                        "       %s seq K N L\n", argv[0], argv[0]);
    }

    MPI_Finalize();
    return result;
}
