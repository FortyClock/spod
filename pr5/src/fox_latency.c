#include <stdio.h>
#include <stdlib.h>

#include <mpi.h>

int main(int argc, char **argv)
{
    const int sizes[] = {8, 200, 5000, 20000, 80000, 500000, 2000000, 8000000};
    enum { WARMUP = 16, TRIALS = 7 };

    MPI_Init(&argc, &argv);
    int rank, processes;
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &processes);
    if (processes != 2) {
        if (rank == 0)
            fputs("fox_latency requires two processes\n", stderr);
        MPI_Finalize();
        return EXIT_FAILURE;
    }
    unsigned char *buffer = calloc(8000000, 1);
    if (!buffer)
        MPI_Abort(MPI_COMM_WORLD, EXIT_FAILURE);

    if (rank == 0)
        puts("bytes,trial,round_trips,one_way_s");
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); ++s) {
        int bytes = sizes[s];
        int repeats = bytes < 100000 ? 2000 : 128;
        for (int trial = 0; trial <= TRIALS; ++trial) {
            MPI_Barrier(MPI_COMM_WORLD);
            double start = MPI_Wtime();
            int round_trips = trial == 0 ? WARMUP : repeats;
            for (int r = 0; r < round_trips; ++r) {
                if (rank == 0) {
                    MPI_Send(buffer, bytes, MPI_BYTE, 1, 0, MPI_COMM_WORLD);
                    MPI_Recv(buffer, bytes, MPI_BYTE, 1, 0, MPI_COMM_WORLD, MPI_STATUS_IGNORE);
                } else {
                    MPI_Recv(buffer, bytes, MPI_BYTE, 0, 0, MPI_COMM_WORLD, MPI_STATUS_IGNORE);
                    MPI_Send(buffer, bytes, MPI_BYTE, 0, 0, MPI_COMM_WORLD);
                }
            }
            double seconds = MPI_Wtime() - start;
            if (rank == 0 && trial > 0)
                printf("%d,%d,%d,%.12g\n", bytes, trial, round_trips,
                       seconds / (2 * round_trips));
        }
    }

    free(buffer);
    MPI_Finalize();
    return EXIT_SUCCESS;
}
