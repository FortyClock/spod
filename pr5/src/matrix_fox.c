#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mpi.h>

typedef int64_t Cell;

typedef struct {
    MPI_Comm grid;
    MPI_Comm row;
    MPI_Datatype block_type;
    int side, block, stride;
    int rank, row_index, column_index, below, above;
    int *counts, *offsets;
    Cell *a, *b, *c, *broadcast_a;
} Fox;

static void *allocate(size_t count, size_t width)
{
    void *result = count <= SIZE_MAX / width ? calloc(count, width) : NULL;
    if (!result) {
        fputs("Unable to allocate matrices or MPI block buffers\n", stderr);
        MPI_Abort(MPI_COMM_WORLD, EXIT_FAILURE);
        exit(EXIT_FAILURE);
    }
    return result;
}

static bool parse_integer(const char *text, int64_t *value)
{
    char *end;
    errno = 0;
    intmax_t result = strtoimax(text, &end, 10);
    if (errno || text == end || *end != '\0' ||
        result < INT64_MIN || result > INT64_MAX)
        return false;
    *value = (int64_t)result;
    return true;
}

static bool read_integer(FILE *input, int64_t *value)
{
    char token[128];
    return fscanf(input, "%127s", token) == 1 && parse_integer(token, value);
}

static bool read_matrix(FILE *input, Cell *matrix, int m, int stride, uint64_t *maximum)
{
    for (int i = 0; i < m; ++i) {
        for (int j = 0; j < m; ++j) {
            Cell value;
            if (!read_integer(input, &value))
                return false;
            uint64_t magnitude = value < 0 ? 0 - (uint64_t)value : (uint64_t)value;
            if (magnitude > *maximum)
                *maximum = magnitude;
            matrix[(size_t)i * stride + j] = value;
        }
    }
    return true;
}

static void generate_matrix(Cell *matrix, int m, int stride, uint32_t *state)
{
    for (int i = 0; i < m; ++i)
        for (int j = 0; j < m; ++j) {
            *state = *state * UINT32_C(1664525) + UINT32_C(1013904223);
            matrix[(size_t)i * stride + j] = (Cell)((*state >> 16) % 21) - 10;
        }
}

static void multiply_add(const Cell *restrict a, const Cell *restrict b,
                         Cell *restrict c, int order)
{
    enum { TILE = 48 };
    for (int ii = 0; ii < order; ii += TILE)
        for (int kk = 0; kk < order; kk += TILE)
            for (int jj = 0; jj < order; jj += TILE) {
                int i_end = ii + TILE < order ? ii + TILE : order;
                int k_end = kk + TILE < order ? kk + TILE : order;
                int j_end = jj + TILE < order ? jj + TILE : order;
                for (int i = ii; i < i_end; ++i)
                    for (int k = kk; k < k_end; ++k) {
                        Cell aik = a[(size_t)i * order + k];
                        const Cell *row_b = b + (size_t)k * order;
                        Cell *row_c = c + (size_t)i * order;
                        for (int j = jj; j < j_end; ++j)
                            row_c[j] += aik * row_b[j];
                    }
            }
}

static Fox create_grid(int side, int block, int processes)
{
    Fox fox = {.side = side, .block = block, .stride = side * block};
    int dimensions[] = {side, side};
    int periods[] = {1, 0};
    int keep_column_axis[] = {0, 1};
    int coords[2];
    MPI_Cart_create(MPI_COMM_WORLD, 2, dimensions, periods, 0, &fox.grid);
    MPI_Comm_rank(fox.grid, &fox.rank);
    MPI_Cart_coords(fox.grid, fox.rank, 2, coords);
    fox.row_index = coords[0];
    fox.column_index = coords[1];
    MPI_Cart_sub(fox.grid, keep_column_axis, &fox.row);
    MPI_Cart_shift(fox.grid, 0, -1, &fox.below, &fox.above);

    int cells = block * block;
    fox.a = allocate(cells, sizeof(Cell));
    fox.b = allocate(cells, sizeof(Cell));
    fox.c = allocate(cells, sizeof(Cell));
    fox.broadcast_a = allocate(cells, sizeof(Cell));

    MPI_Datatype strided;
    MPI_Type_vector(block, block, fox.stride, MPI_INT64_T, &strided);
    MPI_Type_create_resized(strided, 0, sizeof(Cell), &fox.block_type);
    MPI_Type_commit(&fox.block_type);
    MPI_Type_free(&strided);
    if (fox.rank == 0) {
        fox.counts = allocate(processes, sizeof(int));
        fox.offsets = allocate(processes, sizeof(int));
        for (int rank = 0; rank < processes; ++rank) {
            MPI_Cart_coords(fox.grid, rank, 2, coords);
            fox.counts[rank] = 1;
            fox.offsets[rank] = coords[0] * block * fox.stride + coords[1] * block;
        }
    }
    return fox;
}

static void destroy_grid(Fox *fox)
{
    free(fox->a);
    free(fox->b);
    free(fox->c);
    free(fox->broadcast_a);
    free(fox->counts);
    free(fox->offsets);
    MPI_Type_free(&fox->block_type);
    MPI_Comm_free(&fox->row);
    MPI_Comm_free(&fox->grid);
}

static void fox_kernel(const Fox *fox)
{
    const int cells = fox->block * fox->block;
    for (int step = 0; step < fox->side; ++step) {
        int pivot = (fox->row_index + step) % fox->side;
        int root;
        MPI_Cart_rank(fox->row, &pivot, &root);
        Cell *a = fox->column_index == pivot ? fox->a : fox->broadcast_a;
        MPI_Bcast(a, cells, MPI_INT64_T, root, fox->row);
        multiply_add(a, fox->b, fox->c, fox->block);
        if (step + 1 < fox->side)
            MPI_Sendrecv_replace(fox->b, cells, MPI_INT64_T, fox->above, 0,
                                 fox->below, 0, fox->grid, MPI_STATUS_IGNORE);
    }
}

static void fox_trial(const Fox *fox, const Cell *a, const Cell *b, Cell *c,
                      double timings[2])
{
    int cells = fox->block * fox->block;
    memset(fox->c, 0, (size_t)cells * sizeof(Cell));
    MPI_Barrier(fox->grid);
    double start = MPI_Wtime();
    MPI_Scatterv(a, fox->counts, fox->offsets, fox->block_type,
                 fox->a, cells, MPI_INT64_T, 0, fox->grid);
    MPI_Scatterv(b, fox->counts, fox->offsets, fox->block_type,
                 fox->b, cells, MPI_INT64_T, 0, fox->grid);
    double kernel_start = MPI_Wtime();
    fox_kernel(fox);
    double kernel_end = MPI_Wtime();
    MPI_Gatherv(fox->c, cells, MPI_INT64_T, c, fox->counts, fox->offsets,
                fox->block_type, 0, fox->grid);
    double local[] = {MPI_Wtime() - start, kernel_end - kernel_start};
    MPI_Reduce(local, timings, 2, MPI_DOUBLE, MPI_MAX, 0, fox->grid);
}

static void print_matrix(const Cell *matrix, int m, int stride)
{
    for (int i = 0; i < m; ++i)
        for (int j = 0; j < m; ++j)
            printf("%" PRId64 "%c", matrix[(size_t)i * stride + j],
                   j + 1 == m ? '\n' : ' ');
}

static uint64_t checksum(const Cell *matrix, int m, int stride)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (int i = 0; i < m; ++i)
        for (int j = 0; j < m; ++j)
            hash = (hash ^ (uint64_t)matrix[(size_t)i * stride + j])
                 * UINT64_C(1099511628211);
    return hash;
}

static bool configure(int argc, char **argv, int processes, int options[4],
                      FILE **input)
{
    bool benchmark = argc == 5 && strcmp(argv[2], "--bench") == 0;
    bool from_file = argc == 3 && strcmp(argv[2], "--bench") != 0;
    if ((argc != 2 && !from_file && !benchmark) ||
        (strcmp(argv[1], "seq") != 0 && strcmp(argv[1], "fox") != 0)) {
        fprintf(stderr, "Usage: %s {seq|fox} [input_file | --bench m repeats]\n", argv[0]);
        return false;
    }
    bool parallel = strcmp(argv[1], "fox") == 0;
    int side = 1;
    while ((int64_t)side * side < processes)
        ++side;
    if ((!parallel && processes != 1) ||
        (parallel && (int64_t)side * side != processes)) {
        fputs("seq requires one process. fox requires a square process count.\n", stderr);
        return false;
    }
    if (from_file) {
        *input = fopen(argv[2], "r");
        if (!*input) {
            perror(argv[2]);
            return false;
        }
    }
    int64_t m, repeats = 0;
    bool valid = benchmark ? parse_integer(argv[3], &m) && parse_integer(argv[4], &repeats)
                           : read_integer(*input, &m);
    if (!valid || m < 1 || m > INT_MAX || (benchmark && (repeats < 1 || repeats >= INT_MAX))) {
        fputs("Expected positive matrix order and benchmark repeat count\n", stderr);
        return false;
    }
    int64_t padded = ((m + side - 1) / side) * side;
    if (padded > INT_MAX / padded) {
        fputs("Padded matrix exceeds the MPI count/displacement range\n", stderr);
        return false;
    }
    options[0] = (int)m;
    options[1] = (int)repeats;
    options[2] = parallel;
    options[3] = side;
    return true;
}

int main(int argc, char **argv)
{
    MPI_Init(&argc, &argv);
    int rank, processes;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &processes);
    int options[4] = {0};
    FILE *input = stdin;
    if (rank == 0)
        configure(argc, argv, processes, options, &input);
    MPI_Bcast(options, 4, MPI_INT, 0, MPI_COMM_WORLD);
    if (options[0] == 0) {
        if (input && input != stdin)
            fclose(input);
        MPI_Finalize();
        return EXIT_FAILURE;
    }

    int m = options[0], repeats = options[1], side = options[3];
    bool parallel = options[2];
    int block = (m + side - 1) / side, stride = block * side;
    size_t cells = (size_t)stride * stride;
    Cell *a = NULL, *b = NULL, *c = NULL;
    int valid = 1;
    if (rank == 0) {
        a = allocate(cells, sizeof(Cell));
        b = allocate(cells, sizeof(Cell));
        c = allocate(cells, sizeof(Cell));
        if (repeats) {
            uint32_t state = 1;
            generate_matrix(a, m, stride, &state);
            generate_matrix(b, m, stride, &state);
        } else {
            uint64_t max_a = 0, max_b = 0;
            valid = read_matrix(input, a, m, stride, &max_a) &&
                    read_matrix(input, b, m, stride, &max_b);
            if (input != stdin)
                fclose(input);
            if (valid && max_a && max_b > (uint64_t)INT64_MAX / max_a / (uint64_t)m) {
                fputs("Input magnitude may overflow signed 64-bit accumulation\n", stderr);
                valid = 0;
            } else if (!valid) {
                fputs("Expected two complete square integer matrices\n", stderr);
            }
        }
    }
    MPI_Bcast(&valid, 1, MPI_INT, 0, MPI_COMM_WORLD);
    if (!valid) {
        free(a);
        free(b);
        free(c);
        MPI_Finalize();
        return EXIT_FAILURE;
    }

    Fox fox;
    if (parallel)
        fox = create_grid(side, block, processes);
    for (int trial = 0; trial <= repeats; ++trial) {
        double seconds[2];
        if (parallel) {
            fox_trial(&fox, a, b, c, seconds);
        } else {
            memset(c, 0, cells * sizeof(Cell));
            double start = MPI_Wtime();
            multiply_add(a, b, c, m);
            seconds[0] = seconds[1] = MPI_Wtime() - start;
        }
        if (rank == 0 && trial > 0)
            printf("%d,%d,%d,%.12g,%.12g,%016" PRIx64 "\n",
                   m, processes, trial, seconds[0], seconds[1], checksum(c, m, stride));
    }

    if (rank == 0 && !repeats)
        print_matrix(c, m, stride);
    if (parallel)
        destroy_grid(&fox);
    free(a);
    free(b);
    free(c);
    MPI_Finalize();
    return EXIT_SUCCESS;
}
